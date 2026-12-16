#!/bin/sh
# ffmpeg-libs.sh <ps5|pc> - build the small part of FFmpeg the player needs, as static libraries, into
# build/ffmpeg/<target>: the MP4 reader, the H.264 and AAC decoders, picture scaling and sound resampling.
# Nothing else is compiled in (no network code: the app hands FFmpeg the bytes itself). LGPL 2.1 or later.
# Run from this repository's folder inside the build image. The source is fetched from FFmpeg's repository at a fixed tag.
set -e
T=$1; [ "$T" = ps5 ] || [ "$T" = pc ] || { echo "usage: $0 ps5|pc"; exit 2; }
TAG=n7.1.1
HERE=$(pwd); SRC=$HERE/build/ffmpeg/src; OUT=$HERE/build/ffmpeg/$T; W=${FF_WORK:-/tmp/ffmpeg-$T}
J=$(nproc); [ "$J" -gt 6 ] && J=6
mkdir -p "$HERE/build/ffmpeg" "$OUT"
git config --global --add safe.directory '*' 2>/dev/null || true
if [ ! -d "$SRC" ]; then
    rm -rf "$SRC.tmp"; git -c advice.detachedHead=false clone -q --depth 1 -b $TAG https://github.com/FFmpeg/FFmpeg "$SRC.tmp"; mv "$SRC.tmp" "$SRC"
fi
# build from a copy inside the container: the mounted Windows folder is slow and has no symlinks
rm -rf "$W"; mkdir -p "$W"; cp -r "$SRC" "$W/src"; cd "$W/src"

COMMON="--prefix=$OUT --enable-static --disable-shared --disable-programs --disable-doc --disable-debug
  --disable-autodetect --disable-network --disable-avdevice --disable-avfilter --disable-everything
  --enable-demuxer=mov --enable-demuxer=mpegts --enable-demuxer=aac --enable-decoder=h264 --enable-decoder=aac --enable-parser=h264 --enable-parser=aac
  --enable-swscale --enable-swresample --enable-pic"
if [ "$T" = ps5 ]; then
    SDK=${PS5_PAYLOAD_SDK:?}
    ./configure $COMMON --enable-cross-compile --target-os=freebsd --arch=x86_64 --cpu=znver2 \
        --cc="$SDK/bin/prospero-clang" --host-cc=clang --ar=llvm-ar --ranlib=llvm-ranlib --nm=llvm-nm --strip=llvm-strip \
        --extra-cflags="-target x86_64-sie-ps5 -D_BSD_SOURCE" >"$W/configure.log" 2>&1 || { tail -40 "$W/configure.log"; tail -60 ffbuild/config.log; exit 1; }
else
    ./configure $COMMON --cc=clang >"$W/configure.log" 2>&1 || { tail -40 "$W/configure.log"; exit 1; }
fi
make -j$J >"$W/build.log" 2>&1 || { grep -n "error" "$W/build.log" | head -30; tail -30 "$W/build.log"; exit 1; }
make install >>"$W/build.log" 2>&1 || { tail -30 "$W/build.log"; exit 1; }
cp "$W/configure.log" "$OUT/configure.log"
echo "==== $T: done"; ls -la "$OUT/lib" | grep '\.a$'
