#!/usr/bin/env bash
# build.sh: builds pixi-boot.img from init.c and optionally flashes it
#
#   ./build.sh          build only
#   ./build.sh flash    build and flash to "boot" via fastboot
#                       (tablet in fastboot mode, connected via USB)
#
# Expects in the project folder: init.c, mtkhdr.py, stock/bootimg.cfg, stock/zImage

set -euo pipefail
cd "$(dirname "$0")"

CC=arm-linux-gnueabihf-gcc
MUPDF=${MUPDF:-$HOME/Projekte/mupdf}
FFMPEG=${FFMPEG:-$HOME/Projekte/ffmpeg-arm}
PLATFORM_TOOLS=/mnt/c/platform-tools
OUT=pixi-boot.img

step() { printf '\n\033[1;34m==> %s\033[0m\n' "$*"; }

step "Compiling init"
[[ -f "$MUPDF/build/arm/libmupdf.a" ]] || { echo "MuPDF not found in $MUPDF"; exit 1; }
[[ -f "$FFMPEG/lib/libavcodec.a" ]] || { echo "FFmpeg not found in $FFMPEG, run ./build-ffmpeg.sh first"; exit 1; }
$CC -static -O2 -s -Wall -I"$MUPDF/include" -I"$FFMPEG/include" -o init init.c \
    -L"$MUPDF/build/arm" -L"$FFMPEG/lib" -lmupdf -lmupdf-third \
    -lavformat -lavcodec -lswscale -lswresample -lavutil -lm

step "Preparing rootfs"
mkdir -p rootfs/dev rootfs/proc rootfs/sys
cp init rootfs/init
chmod 755 rootfs/init

step "Packing ramdisk"
(cd rootfs && find . | cpio -o -H newc --owner=0:0 --quiet | gzip -9) > ramdisk.cpio.gz
python3 mtkhdr.py ROOTFS ramdisk.cpio.gz ramdisk_mtk.img

step "Building boot image"
abootimg --create "$OUT" -f stock/bootimg.cfg -k stock/zImage -r ramdisk_mtk.img >/dev/null
printf 'init:       %7d bytes\n' "$(stat -c %s init)"
printf 'ramdisk:    %7d bytes\n' "$(stat -c %s ramdisk_mtk.img)"
printf 'boot image: %7d bytes (partition: %s)\n' "$(stat -c %s "$OUT")" "$(grep -i bootsize stock/bootimg.cfg | cut -d= -f2)"

step "Copying to Windows"
cp "$OUT" "$PLATFORM_TOOLS/"
echo "$PLATFORM_TOOLS/$OUT"

if [[ "${1:-}" == "flash" ]]; then
    step "Flashing (boot)"
    # run fastboot.exe from WSL inside the Windows folder so it finds the image
    (cd "$PLATFORM_TOOLS" && ./fastboot.exe flash boot "$OUT")
    echo
    echo "Done. Unplug the cable and power on the tablet normally."
else
    echo
    echo "Done. To flash:  ./build.sh flash   (tablet in fastboot mode)"
fi
