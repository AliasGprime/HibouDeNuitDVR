#!/bin/bash
# Called by build.bat, under WSL, with the environment of Visual Studio: builds FFmpeg's H.265 decoder as static
# libraries for the Windows program, in windows/build/ffmpeg. Windows has no H.265 decoder of its own (it is sold in
# the Microsoft Store), and this way there is nothing to install.
# Needs in WSL: sudo apt install make nasm curl xz-utils
set -eu
OUT="$(cd "$(dirname "$0")" && pwd)/build/ffmpeg"
FFMPEG_VERSION=7.1.1   # same as linux/build.sh
FFMPEG_SHA256=733984395e0dbbe5c046abda2dc49a5544e7e0e1e2366bba849222ae9e3a03b1
BUILD="${HIBOU_BUILD_DIR:-$HOME/hibou-build}"   # a native Linux folder: FFmpeg does not build in a path with spaces
SRC="$BUILD/windows/ffmpeg-$FFMPEG_VERSION"
TARBALL="$BUILD/ffmpeg-$FFMPEG_VERSION.tar.xz"

mkdir -p "$BUILD/windows"
[ -f "$TARBALL" ] || curl -fL --proto '=https' -o "$TARBALL" "https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VERSION.tar.xz"
echo "$FFMPEG_SHA256  $TARBALL" | sha256sum -c -
rm -rf "$SRC"
tar -xJf "$TARBALL" -C "$BUILD/windows"
cd "$SRC"
./configure --prefix="$SRC/out" --toolchain=msvc --arch=x86_64 --target-os=win64 --extra-cflags=-MT \
    --disable-everything --disable-autodetect --disable-programs --disable-doc --disable-network \
    --disable-avdevice --disable-avformat --disable-avfilter --disable-swscale --disable-swresample \
    --enable-static --disable-shared --disable-debug \
    --enable-decoder=hevc
make -j"$(nproc)"
make install
mkdir -p "$OUT"
cp -r out/include "$OUT/"
cp out/lib/libavcodec.a "$OUT/avcodec.lib"
cp out/lib/libavutil.a "$OUT/avutil.lib"
