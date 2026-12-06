# Pixi-Reader

A minimal operating system for the **Alcatel OneTouch Pixi 3 (8)** tablet (model 8070, MediaTek MT8127) that replaces Android completely.

Only the stock Linux kernel (3.10.54) is kept. Everything after it is **one statically linked C program** that runs as `/init` (PID 1): no shell, no dynamic libraries, no Android services. It draws straight into the framebuffer, reads the touchscreen from the input subsystem and talks to the hardware through the vendor kernel drivers.

<p align="center"><img src="images/tablet.jpg" width="300"></p>

## Features

- **Reading:** PDF, EPUB, TXT, CBZ and images (MuPDF), library with folders, search, on-screen keyboard, reading position per book, portrait and landscape, zoom
- **Text editor** for TXT files
- **Audio:** MP3, WAV, OGG, M4A/AAC, FLAC, Opus through speaker or headphones, driven directly through MediaTek's `/dev/eac` driver (there is no ALSA device on this kernel)
- **Video:** FFmpeg software decoding, synchronized to the audio clock
- **Voice memos** with the built-in microphone
- **Screenshots** with power + volume up (PNG, portrait and landscape)
- **Device:** microSD card, USB mass storage mode, charging screen while powered off, clean shutdown, custom boot logo
- German and English UI

**Camera (work in progress):** both sensors (OV5670 rear, OV2680 front) are detected and stream into the SoC. Capturing frames into memory is not done yet.

<p align="center">
  <img src="images/library.png" width="200">
  <img src="images/reader-menu.png" width="200">
  <img src="images/audio.png" width="200">
</p>

## Documentation

The full write-up covers the whole project chronologically, with every command and how each problem was tracked down: getting access to the device (BROM, fastboot, TWRP), a failing eMMC, the MediaTek boot image format, and reverse engineering the audio and camera register sequences.

- [Project report (English)](Pixi-Reader-Report-EN.md)
- [Projektbericht (Deutsch)](Pixi-Reader-Bericht-DE.md)

## How it works

```
partition boot = Android boot image
  +-- kernel   stock zImage (with its 512-byte MediaTek header)
  +-- ramdisk  cpio.gz with MediaTek header, containing only /init
```

`/init` does what an operating system normally does: mounts `/proc`, `/sys` and `/data`, creates device nodes itself (the stock kernel has no `devtmpfs`), enables the touch controller, handles the power button and shuts down cleanly.

## Repository layout

| File | Purpose |
|---|---|
| `init.c` | the whole system (reader, audio, video, recording, storage, power) |
| `build.sh` | compiles `init`, packs the ramdisk and builds `pixi-boot.img`, `./build.sh flash` also flashes it |
| `build-ffmpeg.sh` | builds a small static FFmpeg for ARMv7/NEON (run once) |
| `mtkhdr.py` | prepends the 512-byte MediaTek header to the ramdisk |
| `audio/` | single-header audio decoders (minimp3, dr_wav, stb_vorbis) |
| `stock/bootimg.cfg` | boot image parameters of the stock firmware (addresses, page size) |

## Building

Tested on Ubuntu under WSL.

```bash
sudo apt install gcc-arm-linux-gnueabihf g++-arm-linux-gnueabihf abootimg cpio python3 git make
```

**1. MuPDF** (once):

```bash
git clone --depth 1 --branch 1.24.10 --recurse-submodules --shallow-submodules \
    https://github.com/ArtifexSoftware/mupdf.git ~/Projekte/mupdf
cd ~/Projekte/mupdf
make -j$(nproc) build=release OS=Linux OUT=build/arm \
    CC=arm-linux-gnueabihf-gcc CXX=arm-linux-gnueabihf-g++ \
    AR=arm-linux-gnueabihf-ar LD=arm-linux-gnueabihf-ld \
    HAVE_OBJCOPY=no HAVE_X11=no HAVE_GLUT=no HAVE_CURL=no \
    HAVE_LEPTONICA=no HAVE_TESSERACT=no \
    XCFLAGS="-DTOFU -DTOFU_CJK -DFZ_ENABLE_JS=0 -DFZ_ENABLE_ICC=0" libs
```

If the build fails with `$'\r': command not found`, run `git config --global core.autocrlf false` and clone again.

**2. FFmpeg** (once):

```bash
./build-ffmpeg.sh
```

**3. Stock kernel.** The vendor kernel is not part of this repository. Dump the `boot` partition of your own tablet (for example from TWRP) and extract it into `stock/`. The offset and size below are those of model 8070. Check them in `/proc/dumchar_info`.

```bash
adb shell "dd if=/dev/block/mmcblk0 of=/tmp/boot.img bs=512 skip=125952 count=32768"
adb pull /tmp/boot.img
cd stock && abootimg -x ../boot.img      # -> bootimg.cfg, zImage, initrd.img
```

**4. Build:**

```bash
./build.sh
```

`build.sh` looks for MuPDF in `~/Projekte/mupdf` and FFmpeg in `~/Projekte/ffmpeg-arm` (override with `MUPDF=...` and `FFMPEG=...`). It also copies the image to `/mnt/c/platform-tools`, the Windows folder with `fastboot.exe`. Change `PLATFORM_TOOLS` in the script if yours is elsewhere.

## Flashing

> **Warning:** This replaces Android on the device. Unlocking the bootloader erases all user data. Keep a backup of the stock `boot` partition so you can go back. Use at your own risk.

1. Unlock the bootloader once: `fastboot oem unlock`.
2. Start the tablet in fastboot mode: hold **volume up + power**, choose *Fastboot*, then plug in the USB cable.
3. Flash: `./build.sh flash` (or `fastboot flash boot pixi-boot.img`).
4. Unplug the cable and power the tablet on.

To go back, flash the stock image: `fastboot flash boot boot.img`.

## Testing on the PC

`init` can run under QEMU without the tablet and renders into a raw image instead of the framebuffer:

```bash
sudo apt install qemu-user-static python3-pil
PIXI_FAKEFB=screen.raw PIXI_BOOKS=books qemu-arm-static ./init
python3 -c "from PIL import Image; Image.frombytes('RGBA', (800, 1280), open('screen.raw', 'rb').read(), 'raw', 'BGRA').save('screen.png')"
```

`PIXI_OPEN=<file>` opens a book instead of the library, `PIXI_MENU=1` shows its menu, `PIXI_SHOT=1` saves a screenshot into `books/Screenshots`.

## Third-party code

- [MuPDF](https://github.com/ArtifexSoftware/mupdf) (AGPL-3.0) and [FFmpeg](https://github.com/FFmpeg/FFmpeg) (LGPL-2.1+) are linked statically when building and are not included in this repository.
- [minimp3](https://github.com/lieff/minimp3) (CC0), [dr_wav](https://github.com/mackron/dr_libs) (Public Domain / MIT-0) and [stb_vorbis](https://github.com/nothings/stb) (Public Domain / MIT) are included in `audio/`.
- The stock kernel and firmware belong to Alcatel/MediaTek and are not included.

## License

AGPL-3.0, see [LICENSE](LICENSE).

## Author

Fabian Saad
