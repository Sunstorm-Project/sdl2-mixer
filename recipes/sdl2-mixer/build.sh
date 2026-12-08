PKG_CODE="SSTsdm"
VERSION="2.8.1"
URL="https://github.com/libsdl-org/SDL_mixer/releases/download/release-2.8.1/SDL2_mixer-2.8.1.tar.gz"
SHA256="cb760211b056bfe44f4a1e180cc7cb201137e4d1572f2002cc1be728efd22660"

build_sdl2_mixer() {
    banner "Building: SDL2_mixer ${VERSION}"
    local staging_destination="${STAGING}/sdl2-mixer"
    rm -rf "$staging_destination" "${WORK}/SDL2_mixer-${VERSION}"

    ensure_deps sdl2-mixer

    download "${URL}" "${SOURCES}/SDL2_mixer-${VERSION}.tar.gz"
    verify_sha256 "${SOURCES}/SDL2_mixer-${VERSION}.tar.gz" "${SHA256}"
    cd "$WORK" && tar xf "${SOURCES}/SDL2_mixer-${VERSION}.tar.gz"

    local source_tree="${WORK}/SDL2_mixer-${VERSION}"
    local package_directory="${PACKAGES_DIR}/sdl2-mixer"

    # Drop the Solaris native-MIDI backend into the tree and teach
    # configure.ac that Solaris wants native MIDI. The existing SOURCES
    # glob then picks up native_midi_solaris.c automatically.
    cp "${package_directory}/native_midi_solaris.c" \
       "${source_tree}/src/codecs/native_midi/"
    ( cd "${source_tree}" && \
        patch -p1 < "${package_directory}/patches/0001-enable-solaris-native-midi.patch" ) \
        || { log "  configure.ac patch FAILED"; return 1; }
    # SDL2_mixer 2.8.1's configure.ac doesn't declare AC_CONFIG_MACRO_DIRS,
    # so libtoolize doesn't know to update the bundled acinclude/libtool*.m4
    # (frozen at 2.2.6) to match Debian 2.4.7's runtime libtool — yielding
    # `libtool: Version mismatch error` from autoreconf'd configure.  Inject
    # AC_CONFIG_MACRO_DIRS([acinclude]) right after AC_INIT so libtoolize -fi
    # writes fresh 2.4.7 macros into acinclude/, then autoreconf produces a
    # consistent configure script.
    #
    # Also: -I acinclude so aclocal pulls in AX_COMPUTE_RELATIVE_PATHS
    # (autoconf-archive macro shipped there but never auto-included).
    if ! grep -q 'AC_CONFIG_MACRO_DIRS' "${source_tree}/configure.ac"; then
        sed -i '/^AC_INIT(/,/^)/{/^)/a\
AC_CONFIG_MACRO_DIRS([acinclude])
}' "${source_tree}/configure.ac"
    fi

    ( cd "${source_tree}" && \
        autoreconf -fi -I acinclude ) \
        > "${LOGS}/sdl2-mixer-autoreconf.log" 2>&1 \
        || { log "  autoreconf FAILED:"; tail -20 "${LOGS}/sdl2-mixer-autoreconf.log"; return 1; }

    std_cross_build sdl2-mixer "${source_tree}" "$staging_destination" \
        --disable-music-mp3 \
        --disable-music-flac \
        --disable-music-opus \
        --disable-music-ogg \
        --disable-music-wavpack \
        --disable-music-mod \
        --disable-music-midi-fluidsynth \
        --disable-music-midi-timidity \
        SDL_CFLAGS="-I${SYSROOT}${PREFIX}/include/SDL2" \
        SDL_LIBS="-lSDL2"

    # Stage headers, libs, and pkgconfig for downstream
    cp -rP "${staging_destination}${PREFIX}/lib"/libSDL2_mixer*.so* "${SYSROOT}${PREFIX}/lib/" 2>/dev/null || true
    cp -rP "${staging_destination}${PREFIX}/lib"/libSDL2_mixer*.a   "${SYSROOT}${PREFIX}/lib/" 2>/dev/null || true
    cp -r  "${staging_destination}${PREFIX}/include"/* "${SYSROOT}${PREFIX}/include/" 2>/dev/null || true
    mkdir -p "${SYSROOT}${PREFIX}/lib/pkgconfig"
    cp "${staging_destination}${PREFIX}/lib/pkgconfig"/SDL2_mixer*.pc \
        "${SYSROOT}${PREFIX}/lib/pkgconfig/" 2>/dev/null || true

    pkg_staging "${PKG_CODE}" "${VERSION}" "${staging_destination}" "${PACKAGES_DIR}/sdl2-mixer"
}
