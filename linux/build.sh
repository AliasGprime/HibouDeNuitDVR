#!/bin/sh
# Builds linux/HibouDeNuitDVR-linux-x86_64.
#
# Needs: a C/C++ compiler, cmake, nasm, curl and the Qt 6 development files. On Ubuntu/Debian:
#   sudo apt install build-essential cmake nasm curl qt6-base-dev qt6-webengine-dev
# On Arch/CachyOS:
#   sudo pacman -S --needed base-devel cmake nasm curl qt6-base qt6-webengine
#
# FFmpeg is built from source with only the H.264 and H.265 decoders and linked into the program, so it does
# not depend on the FFmpeg version of the system (Arch updates it often).
# Releases are built on Ubuntu 24.04 (glibc 2.39, Qt 6.4): the program then runs on any newer
# distribution, CachyOS/Arch included.
set -eu
cd "$(dirname "$0")"
HERE=$(pwd)

FFMPEG_VERSION=7.1.1
FFMPEG_SHA256=733984395e0dbbe5c046abda2dc49a5544e7e0e1e2366bba849222ae9e3a03b1
BUILD="${HIBOU_BUILD_DIR:-$HERE/build}"   # a native Linux folder builds faster than /mnt/... under WSL
FF_SRC="$BUILD/ffmpeg-$FFMPEG_VERSION"
FF_PREFIX="$BUILD/ffmpeg-h264-h265"   # new name when the options below change: forces a rebuild
JOBS=$(nproc 2>/dev/null || echo 4)

mkdir -p "$BUILD"
if [ ! -f "$FF_PREFIX/lib/libavcodec.a" ]; then
    if [ ! -d "$FF_SRC" ]; then
        TARBALL="$BUILD/ffmpeg-$FFMPEG_VERSION.tar.xz"
        [ -f "$TARBALL" ] || curl -fL --proto '=https' -o "$TARBALL" "https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VERSION.tar.xz"
        echo "$FFMPEG_SHA256  $TARBALL" | sha256sum -c -
        tar -xJf "$TARBALL" -C "$BUILD"
    fi
    (
        cd "$FF_SRC"
        ./configure --prefix="$FF_PREFIX" \
            --disable-everything --disable-autodetect --disable-programs --disable-doc --disable-network \
            --disable-avdevice --disable-avformat --disable-avfilter --disable-swscale --disable-swresample \
            --enable-static --disable-shared --enable-pic --enable-pthreads \
            --enable-decoder=h264 --enable-parser=h264 \
            --enable-decoder=hevc --enable-parser=hevc
        make -j"$JOBS"
        make install
    )
fi

cmake -S "$HERE" -B "$BUILD/app" -DCMAKE_BUILD_TYPE=Release -DFFMPEG_PREFIX="$FF_PREFIX" ${HIBOU_CMAKE_ARGS:-}
cmake --build "$BUILD/app" -j"$JOBS"
cp "$BUILD/app/hiboudenuitdvr" "$HERE/HibouDeNuitDVR-linux-x86_64"
echo
echo "OK : linux/HibouDeNuitDVR-linux-x86_64 (version $(cat ../VERSION))"
