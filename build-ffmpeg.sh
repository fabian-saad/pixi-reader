#!/usr/bin/env bash
# build-ffmpeg.sh: builds a small static FFmpeg library for the tablet (ARMv7, NEON)
#
#   ./build-ffmpeg.sh            run once (takes a few minutes)
#
# Output: $HOME/Projekte/ffmpeg-arm/{include,lib}, used by build.sh.
# Only what the player needs: MP4/MOV/M4A, MKV/WebM, AVI, MPEG-TS; H.264, MPEG-4, H.263,
# MPEG-1/2; AAC, MP3, AC-3, FLAC, Opus, Vorbis; plus scaling (swscale) and
# audio format conversion (swresample).

set -euo pipefail
SRC=${SRC:-$HOME/Projekte/ffmpeg-src}
OUT=${OUT:-$HOME/Projekte/ffmpeg-arm}

if [[ ! -d "$SRC" ]]; then
    git clone --depth 1 --branch n7.1 https://github.com/FFmpeg/FFmpeg "$SRC"
fi
cd "$SRC"
./configure \
    --prefix="$OUT" \
    --enable-cross-compile --arch=arm --cpu=cortex-a7 --target-os=linux \
    --cross-prefix=arm-linux-gnueabihf- \
    --enable-neon --enable-vfpv3 --enable-thumb \
    --enable-static --disable-shared --enable-pthreads \
    --disable-programs --disable-doc --disable-network --disable-autodetect \
    --disable-everything \
    --enable-avcodec --enable-avformat --enable-avutil --enable-swscale --enable-swresample \
    --disable-avdevice --disable-avfilter --disable-postproc \
    --enable-protocol=file \
    --enable-demuxer=mov,matroska,avi,mpegts,mpegps,flv,aac,mp3,flac,ogg,wav \
    --enable-decoder=h264,mpeg4,h263,mpeg1video,mpeg2video,mjpeg \
    --enable-decoder=aac,aac_latm,mp3,mp3float,mp2,ac3,flac,opus,vorbis,pcm_s16le,pcm_s24le,pcm_u8 \
    --enable-parser=h264,mpeg4video,mpegvideo,aac,aac_latm,mpegaudio,ac3,flac,opus,vorbis \
    --enable-bsf=h264_mp4toannexb,aac_adtstoasc \
    --extra-cflags="-O2" \
    --enable-small
make -j"$(nproc)"
make install
echo "Done: $OUT"
