#!/bin/bash
# Builds the FFmpeg the game's movies need into private/third_party/ffmpeg: libavcodec with the H.264 decoder alone,
# libavutil and libswscale, as shared libraries under the LGPL 2.1 (no GPL or non-free part). Many distributions ship
# an FFmpeg without H.264, so a build meant for other machines carries this one. CMake prefers it once it is there; if
# the game was built before, delete CMakeCache.txt and build.ninja in private/jamboree/build to configure again.
# Usage: tools/build_ffmpeg.sh   (inside the development container; needs curl, clang, make)
set -euo pipefail
cd "$(dirname "$0")/.."
FFMPEG=9.0.3 FFMPEG_SHA=ca9648b3add91f598ae8fecdddc18d8e58adc210efff22fd14a3ed39664aa7da
NASM=3.02 NASM_SHA=87336eba53b4acfe917424ab5d500d2b0054d9f5148d35c2273ccf2cfb712f0d
T=${NX_THIRD_PARTY:-$PWD/private/third_party} JOBS=${JOBS:-8}  # (the package's: tools/linux/package.sh)

fetch() {  # url file sha256
    mkdir -p "$(dirname "$2")"
    [ -f "$2" ] || { curl -fL --proto '=https' -o "$2.part" "$1" && mv "$2.part" "$2"; }
    echo "$3  $2" | sha256sum -c --quiet -
}
unpack() {  # archive directory
    rm -rf "$2" && mkdir -p "$2" && tar -xf "$1" -C "$2" --strip-components=1
}

fetch "https://ffmpeg.org/releases/ffmpeg-$FFMPEG.tar.xz" "$T/dl-ffmpeg/ffmpeg-$FFMPEG.tar.xz" $FFMPEG_SHA
fetch "https://www.nasm.us/pub/nasm/releasebuilds/$NASM/nasm-$NASM.tar.xz" "$T/dl-nasm/nasm-$NASM.tar.xz" $NASM_SHA

# NASM assembles the decoder's SIMD code; only the build uses it.
if [ ! -x "$T/nasm/bin/nasm" ]; then
    unpack "$T/dl-nasm/nasm-$NASM.tar.xz" "$T/build-nasm"
    (cd "$T/build-nasm" && ./configure --prefix="$T/nasm" CC=clang && nice make -j"$JOBS" nasm)
    install -D "$T/build-nasm/nasm" "$T/nasm/bin/nasm"
fi

unpack "$T/dl-ffmpeg/ffmpeg-$FFMPEG.tar.xz" "$T/build-ffmpeg"
(
    cd "$T/build-ffmpeg"
    # The rpath: libavcodec and libswscale find libavutil beside themselves, wherever the folder goes.
    ./configure --prefix="$T/ffmpeg" --cc=clang --x86asmexe="$T/nasm/bin/nasm" \
        --disable-everything --disable-autodetect --disable-programs --disable-doc --disable-network \
        --disable-avdevice --disable-avformat --disable-avfilter --disable-swresample --disable-static \
        --enable-shared --enable-decoder=h264
    # FFmpeg's makefile expands it twice ($(eval)), and the single quotes keep the shell from doing it once more.
    echo "LDSOFLAGS += '-Wl,-rpath,\$\$\$\$ORIGIN'" >> ffbuild/config.mak
    nice make -j"$JOBS"
    rm -rf "$T/ffmpeg"
    make install
    install -m 644 COPYING.LGPLv2.1 LICENSE.md "$T/ffmpeg/"
)
echo "installed in $T/ffmpeg"
