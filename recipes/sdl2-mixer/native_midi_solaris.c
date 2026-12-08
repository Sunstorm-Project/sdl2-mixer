/*
 * native_midi_solaris.c — SDL_mixer native MIDI backend for Solaris 7 SPARC.
 *
 * Streams events to /dev/midi0 (sparc-midi's bppmidi driver → bit-banged
 * 31.25 kbaud MIDI on the BPP parallel port → MT-32 / SC-55 / any external
 * hardware synth). Drops in next to the existing native_midi_{win32,macosx,
 * haiku}.c files; SDL_mixer's configure.ac SOURCES glob picks it up once
 * use_music_midi_native=yes is set for Solaris.
 *
 * Timing model: we walk the merged MIDIEvent list produced by
 * CreateMIDIEventList() (ppqn ticks, absolute per-event). A reference
 * anchor (ref_tick, ref_us) gets rebased on every tempo meta event so
 * subsequent scheduling stays accurate across tempo changes.
 *
 * No software synthesis here — raw MIDI bytes go out the wire. Volume is
 * latched but not applied (punt to the synth's own master volume).
 */

#include "SDL_config.h"

#if defined(__sun) && defined(__SVR4)

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include "SDL.h"
#include "SDL_mixer.h"
#include "native_midi.h"
#include "native_midi_common.h"

#define MIDI_DEVICE      "/dev/midi0"
#define DEFAULT_PPQN     480
#define DEFAULT_TEMPO_US 500000u   /* 120 BPM */

struct _NativeMidiSong {
    MIDIEvent *events;
    Uint16     ppqn;
    int        loops;
};

static NativeMidiSong *current_song   = NULL;
static SDL_Thread     *play_thread    = NULL;
static volatile int    thread_stop    = 0;
static volatile int    thread_paused  = 0;
static int             midi_fd        = -1;
static int             latched_volume = MIX_MAX_VOLUME;
static char            error_msg[256];

static Uint64 now_us(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (Uint64)tv.tv_sec * 1000000ull + (Uint64)tv.tv_usec;
}

static void write_all(int fd, const Uint8 *buf, size_t len)
{
    while (len > 0) {
        ssize_t w = write(fd, buf, len);
        if (w > 0) { buf += w; len -= (size_t)w; continue; }
        if (w < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        return;   /* device gone; drop rest of message */
    }
}

static void send_all_notes_off(int fd)
{
    int ch;
    for (ch = 0; ch < 16; ++ch) {
        Uint8 msg[3];
        msg[0] = (Uint8)(0xB0 | ch);   /* Control Change */
        msg[1] = 123;                   /* All Notes Off */
        msg[2] = 0;
        write_all(fd, msg, 3);
    }
}

static int SDLCALL play_thread_fn(void *data)
{
    NativeMidiSong *song          = (NativeMidiSong *)data;
    int             loops_left    = song->loops;
    Uint16          ppqn          = song->ppqn ? song->ppqn : DEFAULT_PPQN;

    for (;;) {
        Uint32 tempo_us = DEFAULT_TEMPO_US;
        Uint32 ref_tick = 0;
        Uint64 ref_us   = now_us();
        MIDIEvent *ev;

        for (ev = song->events; ev && !thread_stop; ev = ev->next) {
            while (thread_paused && !thread_stop) {
                SDL_Delay(20);
            }
            if (thread_stop) break;

            Uint64 target_us = ref_us +
                (Uint64)(ev->time - ref_tick) * tempo_us / ppqn;
            Uint64 cur_us = now_us();
            if (target_us > cur_us) {
                Uint32 delay_ms = (Uint32)((target_us - cur_us) / 1000ull);
                if (delay_ms > 0) {
                    SDL_Delay(delay_ms);
                }
            }

            if (ev->status == 0xFF) {
                /* Meta event. Only tempo (0x51) matters for timing. */
                if (ev->data[0] == 0x51 && ev->extraLen == 3) {
                    tempo_us = ((Uint32)ev->extraData[0] << 16) |
                               ((Uint32)ev->extraData[1] <<  8) |
                                (Uint32)ev->extraData[2];
                    if (tempo_us == 0) tempo_us = DEFAULT_TEMPO_US;
                    ref_tick = ev->time;
                    ref_us   = now_us();
                }
                continue;
            }

            Uint8 status_nibble = (Uint8)((ev->status >> 4) & 0x0F);
            Uint8 msg[3];
            int   msg_len = 0;

            switch (status_nibble) {
            case MIDI_STATUS_NOTE_OFF:
            case MIDI_STATUS_NOTE_ON:
            case MIDI_STATUS_AFTERTOUCH:
            case MIDI_STATUS_CONTROLLER:
            case MIDI_STATUS_PITCH_WHEEL:
                msg[0]  = ev->status;
                msg[1]  = ev->data[0];
                msg[2]  = ev->data[1];
                msg_len = 3;
                break;
            case MIDI_STATUS_PROG_CHANGE:
            case MIDI_STATUS_PRESSURE:
                msg[0]  = ev->status;
                msg[1]  = ev->data[0];
                msg_len = 2;
                break;
            default:
                break;
            }
            if (msg_len > 0 && midi_fd >= 0) {
                write_all(midi_fd, msg, (size_t)msg_len);
            }
        }

        if (thread_stop) break;
        if (loops_left == 0) break;
        if (loops_left > 0) loops_left--;
        /* loops_left < 0 — loop forever until stopped. */
    }

    if (midi_fd >= 0) {
        send_all_notes_off(midi_fd);
    }
    return 0;
}

int native_midi_detect(void)
{
    int fd = open(MIDI_DEVICE, O_WRONLY | O_NONBLOCK);
    if (fd < 0) {
        SDL_snprintf(error_msg, sizeof(error_msg),
                     "open(%s): %s", MIDI_DEVICE, strerror(errno));
        return 0;
    }
    close(fd);
    return 1;
}

NativeMidiSong *native_midi_loadsong_RW(SDL_RWops *src, int freesrc)
{
    NativeMidiSong *song = (NativeMidiSong *)SDL_calloc(1, sizeof(*song));
    if (!song) {
        Mix_OutOfMemory();
        if (freesrc) SDL_RWclose(src);
        return NULL;
    }
    song->events = CreateMIDIEventList(src, &song->ppqn);
    if (!song->events) {
        SDL_free(song);
        if (freesrc) SDL_RWclose(src);
        return NULL;
    }
    if (song->ppqn == 0) song->ppqn = DEFAULT_PPQN;
    if (freesrc) SDL_RWclose(src);
    return song;
}

void native_midi_freesong(NativeMidiSong *song)
{
    if (!song) return;
    FreeMIDIEventList(song->events);
    SDL_free(song);
}

void native_midi_start(NativeMidiSong *song, int loops)
{
    native_midi_stop();
    if (!song) return;

    midi_fd = open(MIDI_DEVICE, O_WRONLY);
    if (midi_fd < 0) {
        SDL_snprintf(error_msg, sizeof(error_msg),
                     "open(%s): %s", MIDI_DEVICE, strerror(errno));
        return;
    }

    song->loops   = loops;
    current_song  = song;
    thread_stop   = 0;
    thread_paused = 0;
    play_thread   = SDL_CreateThread(play_thread_fn, "sparc_midi", song);
    if (!play_thread) {
        close(midi_fd);
        midi_fd      = -1;
        current_song = NULL;
    }
}

void native_midi_stop(void)
{
    if (!play_thread) return;
    thread_stop = 1;
    SDL_WaitThread(play_thread, NULL);
    play_thread  = NULL;
    current_song = NULL;
    if (midi_fd >= 0) {
        send_all_notes_off(midi_fd);
        close(midi_fd);
        midi_fd = -1;
    }
}

void native_midi_pause(void)  { thread_paused = 1; }
void native_midi_resume(void) { thread_paused = 0; }
int  native_midi_active(void) { return play_thread != NULL && !thread_stop; }

void native_midi_setvolume(int volume)
{
    /* No software scaling — external synth owns the master volume. */
    latched_volume = volume;
}

const char *native_midi_error(void)
{
    return error_msg;
}

#endif /* __sun && __SVR4 */
