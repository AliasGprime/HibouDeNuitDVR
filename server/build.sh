#!/bin/sh
# Builds server/hibou-dvr (64-bit Linux). Needs: sudo apt install build-essential cmake
set -eu
cd "$(dirname "$0")"
HERE=$(pwd)
BUILD="${HIBOU_BUILD_DIR:-$HERE/build}"
cmake -S "$HERE" -B "$BUILD" ${HIBOU_CMAKE_ARGS:-} >/dev/null
cmake --build "$BUILD" -j"$(nproc)"
strip -o "$HERE/hibou-dvr" "$BUILD/hibou-dvr"
echo "OK : server/hibou-dvr (version $(cat ../VERSION))"
