# Pixi-Reader: a custom minimal operating system for the Alcatel OneTouch Pixi 3 (8)

**Project report** | Fabian Saad | October-December 2026

---

## Contents

1. [Summary](#1-summary)
2. [Background and goal](#2-background-and-goal)
3. [Basic idea and architecture](#3-basic-idea-and-architecture)
4. [Chronological account](#4-chronological-account)
   - 4.1 [Cross-compiler and first init](#41-cross-compiler-and-first-init)
   - 4.2 [Access over USB: mtkclient, drivers and BROM](#42-access-over-usb-mtkclient-drivers-and-brom)
   - 4.3 [Fastboot, TWRP and backup](#43-fastboot-twrp-and-backup)
   - 4.4 [From boot.img to my own system](#44-from-bootimg-to-my-own-system)
   - 4.5 [The PDF reader (up to v0.9)](#45-the-pdf-reader-up-to-v09)
   - 4.6 [Device features (v0.10-v0.27)](#46-device-features-v010-v027)
   - 4.7 [Custom boot logo (v0.28)](#47-custom-boot-logo-v028)
   - 4.8 [More formats and text editor (v1.1-v1.6)](#48-more-formats-and-text-editor-v11-v16)
   - 4.9 [Audio (v1.7)](#49-audio-v17)
   - 4.10 [Video (v1.9)](#410-video-v19)
   - 4.11 [Voice memos (v1.10)](#411-voice-memos-v110)
   - 4.12 [Camera (work in progress)](#412-camera-work-in-progress)
   - 4.13 [Screenshots and SD card (v1.11-v1.12)](#413-screenshots-and-sd-card-v111-v112)
5. [Final state](#5-final-state)
6. [Lessons learned](#6-lessons-learned)
7. [Open points](#7-open-points)
8. [Use of AI](#8-use-of-ai)
9. [Appendix](#9-appendix)

---

## 1 Summary

<img src="images/tablet.jpg" width="250" align="right" hspace="20">

On an old Android tablet (Alcatel OneTouch Pixi 3 (8), model 8070, MediaTek MT8127) I completely replaced Android with my own minimal system. Only the Linux kernel (3.10.54) remains from the original. Everything that runs after the kernel is a single, self-written, statically linked C program that starts as `/init` (PID 1). In this system there is no shell, no dynamic libraries and no Android service.

The program draws directly into the framebuffer, reads the touchscreen raw from the input subsystem and can:

- display PDF, EPUB, TXT, CBZ and images (MuPDF), with a library, folders, search and a text editor
- play audio (MP3, WAV, OGG, M4A/AAC, FLAC, Opus) through the speaker and headphones, without ALSA, directly through the MediaTek driver `/dev/eac`, whose power-up sequences I extracted from Android's original audio driver
- play videos (FFmpeg, pure software decoding, synchronized to the audio clock)
- record audio with the built-in microphone
- mount microSD cards and show up on the PC as a USB mass storage device
- charge while powered off (own charging screen) and shut down cleanly
- boot with its own boot logo
- take screenshots with power + volume up

For the camera I got as far as both sensors (OV5670 rear, OV2680 front) being detected and the frames arriving at the chip. Writing the frames to memory is still open (sections 4.12 and 7).

Most of the work was not programming the reader but the way there: getting access to the device at all, recognizing a defective eMMC, understanding the boot image format and driving hardware for which there is no documentation.

| | |
|---|---|
| Device | Alcatel OneTouch Pixi 3 (8) WiFi, model 8070, FCC ID 2ACCJB025 |
| SoC / PMIC | MediaTek MT8127 (ARMv7, 4 cores) / MT6323 (also contains the audio codec) |
| RAM / flash | 1 GB / 16 GB eMMC (14.4 GiB usable, partly worn out) |
| Display / touch | 800 x 1280, 32 bpp, framebuffer `/dev/graphics/fb0` / Goodix GT9xx (`mtk-tpd`) |
| Kernel | original kernel 3.10.54 from the stock firmware (unchanged) |
| Bootloader | lk ("KR080", fastboot 0.5), unlocked with `fastboot oem unlock` |
| Recovery | TWRP 3.0.2.0 (no-touch): serves as a workshop with root ADB |
| Own system | `boot` partition: original kernel + own ramdisk with a single program (`/init`) |
| Libraries | MuPDF 1.24.10, FFmpeg 7.1, minimp3, dr_wav, stb_vorbis (all statically linked) |
| Development PC | Windows 11 with WSL (Ubuntu), cross-compiler `arm-linux-gnueabihf-gcc` |

---

## 2 Background and goal

The tablet had been lying around unused for a long time (years) and got stuck while booting, and even a factory reset did not help. As it turned out later, the flash memory (eMMC) is partly worn out and returns wrong data there, including in the system partition (4.3.5).

My goal was to learn from it how a Linux system really boots and to get my first real experience with hardware. It was supposed to become an e-reader that shows a book right after switching it on. Since the tablet did not work anyway, it was allowed to break in the worst case.

---

## 3 Basic idea and architecture

A MediaTek device boots in several stages, each one loads the next:

```
1. BROM       built into the chip, cannot be changed
              -> loads the preloader
2. Preloader  on the eMMC (boot area mmcblk0boot0)
              -> sets up the RAM, loads lk
3. lk         bootloader on the eMMC (partition uboot)
              -> shows the logo, offers fastboot and the boot menu,
                 detects the charger, loads the boot partition
4. Kernel     Linux kernel from boot.img (partition boot)
              -> starts the drivers, unpacks the ramdisk
5. /init      first program from the ramdisk (PID 1)
              -> on Android: starts the services and the UI
              -> in my system: the Pixi-Reader
```

My idea was to leave stages 1 to 4 unchanged and only replace stage 5. The original kernel contains all drivers for exactly this device (display, touch, eMMC, battery, audio, camera). The ramdisk, on the other hand, is just a packed directory (cpio + gzip) that the kernel unpacks at boot. If my own program sits there instead of Android's `init`, the kernel simply starts my program as PID 1.

This results in the following layout:

```
partition boot     = Android boot image
  +-- kernel       zImage from the stock firmware (with MTK header "KERNEL")
  +-- ramdisk      cpio.gz (with MTK header "ROOTFS"), contains:
        +-- /init            my program (statically linked, ARM)
        +-- /dev /proc /sys  empty directories

partition recovery = TWRP (root shell over ADB, for testing and copying)
partition userdata = /data (ext4): settings, reading positions, books
microSD            = books, music, videos (FAT32)
```

---

## 4 Chronological account

The sections follow the order in which I worked and are grouped by topic. The first versions of `init` did not have a version number yet. From v0.3 on, the sections give the version in which a feature was added.

### 4.1 Cross-compiler and first `init`

Building happens under WSL (Ubuntu) for ARM. The program is statically linked because the ramdisk has neither a libc nor a dynamic linker.

```bash
sudo apt update
sudo apt install gcc-arm-linux-gnueabihf cpio gzip file

arm-linux-gnueabihf-gcc -static -O2 -Wall -o init init.c
file init
# init: ELF 32-bit LSB executable, ARM, EABI5 ..., statically linked, for GNU/Linux 3.2.0

mkdir -p rootfs/{dev,proc,sys}
cp init rootfs/init && chmod 755 rootfs/init
cd rootfs && find . | cpio -o -H newc | gzip > ../ramdisk.cpio.gz
```

I build in the WSL Linux file system and not on the Windows drive (`/mnt/c`), because file permissions are not stored reliably there. The first version of `init.c` was tiny and was only meant to prove that my own code runs:

- Mount `/proc`, `/sys`, `/dev`. If the kernel has no `devtmpfs`, use a `tmpfs` and create the device nodes myself with `mknod` (`/dev/kmsg` 1:11, `/dev/graphics/fb0` 29:0, `/dev/input/eventN` 13:64+N). This precaution later turned out to be necessary: the stock kernel really has no `devtmpfs`.
- Turn on the backlight: write `255` to `/sys/class/leds/lcd-backlight/brightness`.
- Open the framebuffer, map it with `mmap`, fill it blue, show it with `FBIOPAN_DISPLAY`.
- Go through all `/dev/input/event*`, use `EVIOCGABS` to look for the device with `ABS_MT_POSITION_X/Y` (touchscreen) and draw a white square at every touch.
- Status messages via colors (e.g. red stripe = no touch device found) and via `/dev/kmsg` into the kernel log, because there is no console.

### 4.2 Access over USB: mtkclient, drivers and BROM

#### 4.2.1 Android no longer boots

The plan was to collect information over ADB and back up the partitions. But Android always got stuck during boot, and even after more than two hours and an additional *wipe cache partition* nothing came of it. Recovery and bootloader still worked, Android did not. So there was no ADB. (I found the actual cause later: the flash memory is worn out in parts of the system partition, see 4.3.5.)

#### 4.2.2 MediaTek flash mode with mtkclient

Below the operating system, MediaTek chips have two service interfaces over USB: **BROM** (USB ID `0E8D:0003`) and **preloader** (`0E8D:2000`). Both are only reachable for a short moment after plugging in. The open-source tool [mtkclient](https://github.com/bkerler/mtkclient) can read and write the flash through them.

```powershell
python mtk.py rf C:\pixi-backup\full_dump.bin
```

Result: `Waiting for PreLoader VCOM`, and after plugging in, an endless loop of:

```
Preloader - [LIB]: Status: Handshake failed, retrying...
```

No matter which button combination I used.

#### 4.2.3 Missing driver

My first guess was a missing driver. I took *MediaTek PreLoader USB VCOM (Android)* from the Microsoft Update Catalog. The installation first failed with "file not found": according to `cdc-acm.inf`, the driver is in a subfolder `x64`, but Explorer extracts `.cab` files without folders. Extracted with `cabextract`, it could be installed:

```powershell
pnputil /add-driver C:\mtk-driver\cdc-acm.inf /install
```

To see what Windows sees of the tablet at all:

```powershell
Get-PnpDevice | Where-Object InstanceId -like "*VID_0E8D*" | Format-Table Status, Class, FriendlyName, InstanceId -AutoSize
```

It showed two things: an "MT65xx Preloader" (`PID_2000`) without a driver class and a "USB Serial Device (COM3)" with `PID_0003` (so at some point the tablet had been in BROM mode without me noticing, and Windows had loaded its own serial driver for it).

I cleaned up old entries like this:

```powershell
pnputil /remove-device "USB\VID_0E8D&PID_2000\6&3365FBAF&0&8"
pnputil /enum-drivers /class Ports      # shows: oem97.inf = cdc-acm.inf (MediaTek)
```

#### 4.2.4 Memory integrity

The MediaTek driver `usb2ser.sys` is blocked by Windows 11 memory integrity (core isolation). Since I did not want to turn off memory integrity, the driver went out again:

```powershell
pnputil /remove-device "<InstanceId>"
pnputil /delete-driver oem97.inf /uninstall
```

Without the driver, mtkclient reported `USB enumeration error: Operation not supported or unimplemented on this platform`. On Windows, mtkclient talks through libusb and needs the filter driver UsbDk for that:

```powershell
Invoke-WebRequest -Uri "https://github.com/daynix/UsbDk/releases/download/v1.00-22/UsbDk_1.0.22_x64.msi" -OutFile "UsbDk_1.0.22_x64.msi"
msiexec /i UsbDk_1.0.22_x64.msi
Get-Service UsbDk
```

After that it stayed at "Handshake failed" in preloader mode, and with buttons held down the enumeration error came back. The explanation: in BROM mode, Windows' own serial driver is attached to the device, so mtkclient has to talk through the COM port (`--serialport`, found with `python mtk.py rs -h`).

#### 4.2.5 BROM handshake works

For the second attempt I had three plans: a) Windows over COM3, b) a Linux VM with the USB device passed through, c) an Ubuntu live stick. I also used a different USB cable.

This time I started mtkclient with `--serialport COM3` and plugged in the powered-off tablet while holding volume up:

```powershell
python mtk.py rs 0 262144 --serialport COM3
```

```
Handshake successful (BROM mode)
CPU: MT8127/MT3367/AC8227L()    HW code: 0x8127
SBC enabled: False   SLA enabled: False   DAA enabled: False
DaHandler - Device is unprotected.
```

Two important pieces of information: the chip is an MT8127 (until then I had assumed an MT8312), and the device is unprotected, so no secure boot (SBC) and no authentication of the download agent (SLA/DAA).

Still, no dump came out of it. The output continued and got stuck here:

```
DALegacy - DRAM config needed for : <CID>
Detected preloader: ...preloader_br6580_weg_l.bin
DALegacy - RAM-Length: 0x0
```

In BROM mode the preloader has not run yet, so the RAM is not initialized. For that, mtkclient's download agent needs the RAM timings from this device's preloader. mtkclient had none for the MT8127 in its collection and took a wrong one (for an MT6580). The right preloader can only be obtained from the device itself.

But I found an XDA thread about exactly this model ("Alcatel OneTouch Pixi 3 (8) WiFi Model 8070 mt8127 Custom Recovery TWRP 3.0.2.0") that confirms the MT8127 and offers a TWRP image.

#### 4.2.6 Dead end: Linux VM

Plan b was a Kali VM in VirtualBox with a USB filter for the tablet:

```powershell
$vb = "C:\Program Files\Oracle\VirtualBox\VBoxManage.exe"
$vm = "<VM name>"
& $vb list extpacks
& $vb extpack install --replace Oracle_VirtualBox_Extension_Pack-7.2.14.vbox-extpack
& $vb modifyvm $vm --usbohci on --usbehci on
& $vb usbfilter add 0 --target $vm --name "MTK Preloader" --vendorid 0e8d --productid 2000
& $vb usbfilter add 1 --target $vm --name "MTK BROM"      --vendorid 0e8d --productid 0003
```

In the VM:

```bash
sudo apt install -y git python3-pip libusb-1.0-0
git clone https://github.com/bkerler/mtkclient && cd mtkclient
pip install -r requirements.txt --break-system-packages
sudo cp Setup/Linux/*.rules /etc/udev/rules.d/ && sudo udevadm control -R
sudo usermod -aG plugdev,dialout $USER
sudo systemctl stop ModemManager        # otherwise grabs serial devices
sudo dmesg -w                           # second terminal: shows new USB devices
python3 mtk.py rs 0 262144
```

The result was "Handshake failed", and `dmesg` showed nothing at all when plugging in. The device never arrived in the VM. Probably the time window of BROM and preloader is too short for USB passthrough. That ruled out the VM.

### 4.3 Fastboot, TWRP and backup

#### 4.3.1 Fastboot

Volume up + power while switching on opens a boot selection menu (Recovery / Fastboot / Normal).

In fastboot mode, `fastboot devices` showed nothing at first. So again, check what Windows sees:

```powershell
Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -match "VID_18D1|VID_0BB4|VID_0E8D" -or $_.Status -ne "OK" }
```

A device "Android" with `USB\VID_0BB4&PID_0C01\<SERIAL>`, status "Error", was found. Only the driver was missing. The official Google USB driver fits here:

```powershell
Invoke-WebRequest "https://dl.google.com/android/repository/usb_driver_r13-windows.zip" -OutFile usb_driver.zip
Expand-Archive usb_driver.zip -DestinationPath C:\
```

```powershell
cd C:\platform-tools
.\fastboot devices
.\fastboot getvar all
```

Among other things, `getvar all` returned `product: KR080`, `kernel: lk`, `unlocked: no`, `secure: yes`, `max-download-size: 134217728` and the complete partition list with sizes (appendix A).

#### 4.3.2 Unlocking the bootloader

With a locked bootloader nothing can be flashed:

```powershell
.\fastboot oem unlock        # (bootloader) Start unlock flow ... OKAY [68.433s]
.\fastboot getvar unlocked   # unlocked: yes
```

Unlocking wipes `userdata`. The other consequences this had only showed up later (see 4.4.3).

#### 4.3.3 TWRP

The file `alcatel-pixi-3-8-twrp-3.0.2.0-no-touch-recovery-v2.2.img` (6.9 MB, scanned for viruses beforehand) comes from the XDA thread. The touchscreen does not work in it, it is operated over ADB.

At first I wanted to load TWRP into RAM only, without overwriting anything:

```powershell
.\fastboot boot alcatel-pixi-3-8-twrp-3.0.2.0-no-touch-recovery-v2.2.img
# Sending 'boot.img' (7098 KB) OKAY
# Booting FAILED (remote: 'unknown command')
```

The bootloader (lk) of this device does not know the `boot` command. The only option left was to write TWRP permanently to the recovery partition. That overwrites the original recovery without a backup, but leaves `boot` (and thus the original kernel) untouched. I took that risk on purpose:

```powershell
.\fastboot flash recovery alcatel-pixi-3-8-twrp-3.0.2.0-no-touch-recovery-v2.2.img
# Sending 'recovery' (7098 KB) OKAY / Writing 'recovery' OKAY [0.385s]
```

I also had the problem that with the USB cable plugged in, the tablet restarted in an endless loop, TWRP too. So I always had to boot without the cable and only plug it in once TWRP was running.

```powershell
.\adb wait-for-device
.\adb devices          # <SERIAL>  device
.\adb shell id         # uid=0(root) gid=0(root)
```

With that I had a root shell on the device for the first time.

#### 4.3.4 Partition layout and backup

```powershell
.\adb shell cat /proc/dumchar_info
.\adb shell ls -l /dev/block/
.\adb shell cat /proc/partitions
```

Findings: the eMMC has 15,133,696 KB, so 16 GB. The preloader lives in the separate boot area `mmcblk0boot0`. The partitions (nvram, seccfg, uboot, boot, recovery, logo etc.) have no device node of their own but sit at fixed offsets in `mmcblk0`. Only `p2` protect_f, `p3` protect_s, `p4` sec_ro, `p5` custom, `p6` system, `p7` cache and `p8` userdata have their own device nodes.

Backup part 1. Boot areas and everything before the `custom` partition (the first 0x6780000 bytes):

```powershell
$adb = "C:\platform-tools\adb.exe"
& $adb shell "dd if=/dev/block/mmcblk0boot0 of=/tmp/boot0.bin"
& $adb shell "dd if=/dev/block/mmcblk0boot1 of=/tmp/boot1.bin"
& $adb shell "dd if=/dev/block/mmcblk0 of=/tmp/user_head.bin bs=524288 count=207"
& $adb pull /tmp/boot0.bin
& $adb pull /tmp/boot1.bin
& $adb pull /tmp/user_head.bin

# compare checksums on the tablet and on the PC
& $adb shell "md5sum /tmp/boot0.bin /tmp/boot1.bin /tmp/user_head.bin"
Get-FileHash -Algorithm MD5 boot0.bin, boot1.bin, user_head.bin
```

All three checksums matched (values in appendix B). `boot0.bin` is the preloader that mtkclient would have needed in BROM mode. That solved the chicken-and-egg problem from 4.2.5.

Backup part 2. The large partitions directly via `adb pull`:

```powershell
& $adb pull /dev/block/mmcblk0p2 protect_f.img
& $adb pull /dev/block/mmcblk0p3 protect_s.img
& $adb pull /dev/block/mmcblk0p4 sec_ro.img
& $adb pull /dev/block/mmcblk0p5 custom.img      # 1.6 GB
& $adb pull /dev/block/mmcblk0p6 android.img     # 700 MB
```

#### 4.3.5 The eMMC returns wrong data

When comparing the checksums, the small partitions matched, but the large ones (`custom` and `system`) did not. The MD5 sum on the tablet was different from that of the copied file.

To narrow down the cause, I went through the possible explanations one by one. First I checked with `adb shell mount` whether the partition might be mounted and change while copying. But only `cache` was mounted. Next, the USB transfer was a suspect. So I ran `md5sum /dev/block/mmcblk0p6` twice directly on the tablet, without USB at all, and still got two different checksums. So the error already happens when reading on the device. However, the kernel did not report a single read error: `dmesg | grep -v binder | grep -iE 'mmc|msdc|crc|timeout|i/o error'` stayed empty. That left the RAM. For that I wrote 200 MB of random data to `/tmp`, which lives in RAM on the tablet, and computed the checksum three times. It was the same every time, so the RAM is fine:

```powershell
& $adb shell "dd if=/dev/urandom of=/tmp/ramtest bs=1048576 count=200"
& $adb shell "md5sum /tmp/ramtest"     # 3x: e4301e2aa5451a1902b2f0492f117603
```

So the eMMC sporadically returns wrong data when reading, without reporting an error. To still get the best possible backup, I read each of the two partitions three times and used a small Python script (`majority.py`) that compares the copies block by block (4096 bytes) and takes the majority for each block. If there is no block majority, it votes byte by byte. Offsets without a majority end up in a `.bad.txt`. I tested the script beforehand with deliberately corrupted test files.

```powershell
& $adb pull /dev/block/mmcblk0p6 android2.img
& $adb pull /dev/block/mmcblk0p6 android3.img
& $adb pull /dev/block/mmcblk0p5 custom2.img
& $adb pull /dev/block/mmcblk0p5 custom3.img
python majority.py android_final.img android.img android2.img android3.img
python majority.py custom_final.img  custom.img  custom2.img  custom3.img
```

The result:

- `system`: 202 of 179,200 blocks suspicious, all in one contiguous range (0x4F52000 to 0x53DB000, about 4.5 MB).
- `custom`: 802 of 409,600 blocks suspicious, 774 of them without any majority.
- In the suspicious blocks, all three copies differ. In the first defective block, 643 of 4096 bytes differ. So this is noise, not a single flipped bit.

So these are not random transfer errors but physically worn-out areas in the flash. That also explained why Android no longer booted: part of the system partition can no longer be read.

Consequences for the project:

- My system lives in `boot` (in the front area, which could be read identically several times) and is loaded completely into RAM at boot.
- Anything I read from the eMMC and want to write back later, I read several times and compare the checksums.
- Books and media belong on a microSD card.

### 4.4 From boot.img to my own system

#### 4.4.1 Taking the boot image apart

The `boot` partition has no device node of its own. It is contained in the backup `user_head.bin` at offset 0x3D80000 (16 MB in size, values from `/proc/dumchar_info`):

```bash
mkdir -p stock && cd stock
dd if=/mnt/c/pixi-backup/twrp/user_head.bin of=boot.img bs=131072 skip=$((0x3D80000/131072)) count=$((0x1000000/131072))
head -c 8 boot.img          # ANDROID!

sudo apt install -y abootimg
abootimg -i boot.img
abootimg -x boot.img        # bootimg.cfg, zImage, initrd.img
```

`abootimg -i` shows a normal Android boot image: page size 2048, kernel 3,694,752 bytes at address 0x80008000, ramdisk 791,281 bytes at 0x84000000, tags at 0x80000100, empty kernel command line.

But when I looked at the extracted files, I noticed that neither the kernel nor the ramdisk starts with its usual signature:

```bash
xxd -l 64 zImage
# 88 16 88 58  a0 5e 38 00  4b 45 52 4e 45 4c 00 ... ("KERNEL") ... ff ff ff
xxd -l 64 initrd.img
# 88 16 88 58  f1 10 0c 00  52 4f 4f 54 46 53 00 ... ("ROOTFS") ... ff ff ff
```

MediaTek puts its own 512-byte header in front of the kernel and the ramdisk: magic `0x58881688` (little endian), then the size of the payload (0x385EA0 = 3,694,240 = file size minus 512), then a 32-byte name, and the rest is padded with `0xFF`. Without this header the bootloader would not accept my ramdisk.

For this I used a small script `mtkhdr.py` (appendix C) and checked it against the original by cutting off the header, generating it again and comparing.

```bash
tail -c +513 stock/initrd.img > /tmp/initrd_raw
python3 mtkhdr.py ROOTFS /tmp/initrd_raw /tmp/initrd_test.img
cmp stock/initrd.img /tmp/initrd_test.img       # no output = bit-for-bit identical
```

I unpacked the original ramdisk for reference (this later became the key to the touch problem):

```bash
mkdir -p ramdisk
tail -c +513 stock/initrd.img | gunzip | (cd ramdisk && cpio -id)
# init, init.rc, init.mt8127.rc, fstab.mt8127, ...
```

#### 4.4.2 First own image

```bash
cd rootfs && find . | cpio -o -H newc --owner=0:0 | gzip > ../ramdisk.cpio.gz && cd ..
python3 mtkhdr.py ROOTFS ramdisk.cpio.gz ramdisk_mtk.img
abootimg --create pixi-boot.img -f stock/bootimg.cfg -k stock/zImage -r ramdisk_mtk.img
abootimg -i pixi-boot.img
cp pixi-boot.img /mnt/c/platform-tools/
```

Kernel and configuration (`bootimg.cfg`) come unchanged from the original, only the ramdisk is new. To be safe, I first wrote the image to the recovery partition and not to `boot`:

```powershell
.\fastboot flash recovery pixi-boot.img
```

I booted into recovery via the boot menu, and the Alcatel logo went on and off every 3 seconds in an endless loop.

#### 4.4.3 The recovery loop: the error was not in my image

Without screen output and without a console I needed another source of information. The MediaTek kernel keeps the log of the previous boot in RAM: `/proc/last_kmsg`. For that, TWRP had to go back onto the recovery partition. But TWRP also kept restarting, so I waited for the short time window with a loop:

```powershell
while ($true) {
  .\adb wait-for-device
  .\adb pull /proc/last_kmsg last_kmsg.txt
  if (Test-Path last_kmsg.txt) { "DONE"; break }
}
```

The log (6521 bytes) showed that it was not my image at all, but Android:

```
EXT4-fs (mmcblk0p8): VFS: Can't find ext4 filesystem
fs_mgr: /emmc@usrdata is wiped ... Suggest recovery
init: fs_mgr_mount_all suggested recovery, so wiping data via recovery.
Restarting system with command 'recovery'.
```

`fastboot oem unlock` had left `userdata` without a file system. Android notices that at boot, stores the command "wipe data" in the `misc` partition and boots into recovery. The original recovery, which could have carried out this command, no longer existed. So: recovery restarts, then Android, which stores the command again and boots into recovery, and so on.

So I deleted the command in `misc` and created the file systems. This bootloader does not know `fastboot erase misc` (`FAILED (remote: 'unknown command')`), so I overwrote the partition with zeros:

```powershell
[IO.File]::WriteAllBytes("C:\platform-tools\zero_misc.img", (New-Object byte[] 524288))
.\fastboot flash misc zero_misc.img
.\fastboot format:ext4 cache
.\fastboot format:ext4 userdata
```

After that TWRP ran stably.

#### 4.4.4 Testing `init` in TWRP

So that I would not have to flash for every attempt, `init.c` got two modes: if it runs as PID 1, it sets up the system. If it is started as a normal program (`getpid() != 1`), it skips that and writes its messages to the console. That way I can run it in TWRP over ADB:

```bash
arm-linux-gnueabihf-gcc -static -O2 -Wall -o init init.c
cp init /mnt/c/platform-tools/pixi-init
```
```powershell
.\adb push pixi-init /tmp/pixi-init
.\adb shell chmod 755 /tmp/pixi-init
.\adb shell /tmp/pixi-init
```

The output (shortened):

```
fb 800x1280 (virt 800x2560), 32 bpp, stride 3200, R16/8 G8/8 B0/8, yoffset 1280
event0: mtk-kpd   event1: ACCDET   event2: hwmdata
Touch on /dev/input/event3 (mtk-tpd), X 0..800, Y 0..1280
```

The screen turned blue. My first own code on the display worked. The pixel format is BGRA with 3200 bytes per line. Only touch events did not arrive.

The check for that: `cat /dev/input/event3 | od -x` returned nothing, and the interrupt counter in `/proc/interrupts` did not go up. I found the explanation by comparing the kernels:

```bash
abootimg -x twrp.img
md5sum zImage ../stock/zImage      # 23e23c95...  vs.  c79d9aea...
```

TWRP brings a different kernel than the original, and that is why it is called "no touch". So a touch test in TWRP says nothing about my system.

#### 4.4.5 My own system boots

Another attempt via the recovery partition again led to irregular restarts, because Android on `boot` kept interfering. So I took Android out of the picture completely: TWRP stays on `recovery`, my image goes onto `boot`. I had put the original `boot.img` aside beforehand.

```powershell
.\fastboot flash recovery alcatel-pixi-3-8-twrp-3.0.2.0-no-touch-recovery-v2.2.img
.\fastboot flash boot pixi-boot.img
```

From here on the tablet is no longer an Android device.

#### 4.4.6 Touchscreen does not work

The screen was blue without a red stripe: the touch device was found, but it did not react. The problem was that there was no console, and `/proc/last_kmsg` did not exist after a hard power-off with the button. So in `init` I mounted the `cache` partition (create the device node with `mknod` 179:7, ext4) and had it write a file `/cache/pixi-diag.txt` after 10 and 20 seconds, with the kernel log (`klogctl`, equivalent to `dmesg`), `/proc/interrupts`, `/proc/bus/input/devices` and `/proc/mounts`. A green bar showed that it was saved, a yellow one that `cache` could not be mounted. It is read out in TWRP:

```powershell
.\adb pull /cache/pixi-diag.txt
.\adb shell "rm /cache/pixi-diag.txt"
```

The log showed that the driver loads cleanly:

```
mtk-tpd: enter tpd_probe
<<-GTP-INFO->> create proc entry gt9xx_config success
tpd_probe, tpd_driver_name=gt9xx
input: mtk-tpd as /devices/virtual/input/input3
```

So the touch controller is a Goodix GT9xx on I2C, but the interrupt counter stayed at 2. An attempt to wake the device with `echo on > /sys/power/state` did not work.

My thinking was: under Android the touchscreen works with exactly this kernel. What does Android's `init` do differently from mine? I searched the init scripts of the original ramdisk:

```bash
grep -rn -iE "tpd|gt9|touch|ctp|tp_" ramdisk/*.rc
# init.mt8127.rc:227:    write /sys/class/misc/tp_cfg/cfg_load_enable 1
```

At boot, Android's `init` writes a `1` into a sysfs file that allows the Goodix driver to load its configuration into the controller. I rebuilt that in `init.c`, but still no touch.

The new diagnostic file showed where the driver was now stuck: in a wait loop with the messages `Request main clock` and `Waiting for FS / /data not mounted`. The driver wants to store a clock calibration under `/data` and waits until `/data` is mounted. So I had `init` mount the `userdata` partition at `/data` (`mknod` 179:8, ext4) before it writes `cfg_load_enable`. After that the touchscreen worked.

So there were two conditions that Android fulfills on the side and that are not documented anywhere. I found both only through the kernel log and the original ramdisk.

#### 4.4.7 Smooth drawing, build pitfalls, `build.sh`

**Smooth drawing**: At first there was one `FBIOPAN_DISPLAY` per touch event (about 100 per second), which waits for the frame flip, plus one line in the kernel log, which the MTK kernel writes to the serial port in a blocking way. Solution: read all pending events at once, update the display once per pass, log nothing per event.

**Build error** `'struct input_event' has no member named 'time'`: On Ubuntu, `time_t` is 64 bits wide for armhf, and there the fields are called `input_event_sec` and `input_event_usec`.

**build.sh** I had typed the build commands one after another. After the compile error, the remaining steps still ran, and the **old** `init` ended up in the image. Since then there is `build.sh` with `set -euo pipefail`, which aborts immediately on any error (appendix C).

```bash
sed -i 's/\r$//' build.sh && chmod +x build.sh
./build.sh           # build only
./build.sh flash     # build and flash to boot via fastboot.exe (called from WSL)
```

### 4.5 The PDF reader (up to v0.9)

#### 4.5.1 Building MuPDF for ARM

To display PDFs I use MuPDF as a library, because ready-made framebuffer viewers like fbpdf are built for keyboard and terminal.

```bash
sudo apt install -y g++-arm-linux-gnueabihf
git clone --depth 1 --branch 1.24.10 --recurse-submodules --shallow-submodules \
    https://github.com/ArtifexSoftware/mupdf.git
cd mupdf
make -j$(nproc) build=release OS=Linux OUT=build/arm \
    CC=arm-linux-gnueabihf-gcc CXX=arm-linux-gnueabihf-g++ \
    AR=arm-linux-gnueabihf-ar LD=arm-linux-gnueabihf-ld \
    HAVE_OBJCOPY=no HAVE_X11=no HAVE_GLUT=no HAVE_CURL=no \
    HAVE_LEPTONICA=no HAVE_TESSERACT=no \
    XCFLAGS="-DTOFU -DTOFU_CJK -DFZ_ENABLE_JS=0 -DFZ_ENABLE_ICC=0" libs
```

Two pitfalls:
1. `HAVE_OBJCOPY=no`: Otherwise MuPDF embeds its fonts with the tools of the build machine and produces x86 objects that cannot be linked into an ARM program. With `no`, the fonts are built in as C source.
2. `$'\r': command not found` in `scripts/hexdump.sh`: In WSL, `core.autocrlf=true` was set (taken over from Git for Windows). Git had checked out the scripts with Windows line endings.

```bash
git config --global core.autocrlf false
git rm --cached -r -q . && git reset --hard -q
file scripts/hexdump.sh            # must not report "with CRLF line terminators"
rm -rf build/arm generated         # and rebuild
```

Result: `build/arm/libmupdf.a` (5.1 MB) and `libmupdf-third.a` (5.7 MB).

#### 4.5.2 First reader

Shortly after, the first version ran: find the first PDF in `/data`, render a page with MuPDF at screen width, copy it line by line into the framebuffer, tapping right/left turns the page, the last page is saved.

At first, PDFs got onto the device via TWRP:

```powershell
.\adb shell "mount /data"
.\adb push "C:\...\book.pdf" /data/
.\adb shell "ls -l /data/*.pdf"
```

Then into the fastboot menu and `./build.sh flash`, and the tablet showed a book after switching on.

#### 4.5.3 Expanding into a full reader (v0.3-v0.9)

Over many small versions, the one-book reader became a complete reader: first a menu with page slider, brightness and battery indicator (still without a version number), then German/English and the reading position per book (v0.3), page number input and landscape mode (v0.4/v0.5) as well as zoom by double tap and with two fingers (v0.6-v0.9). Also worth mentioning:

- The display is always physically 800 x 1280. For landscape mode I calculate with a transformation matrix (`fz_make_matrix(0, 1, -1, 0, W, 0)`).
- Reading positions are stored in `/data/pixi-pages.txt` ("page path" per line). Writing goes to a `.tmp` file, then `fsync` and `rename`. That way a valid file always remains after a power failure.
- Every flash takes time (fastboot menu, flashing, unplugging the cable, booting). That is why `init` has a test mode: with environment variables it writes into a file instead of the framebuffer and can be run under QEMU on the PC:

```bash
PIXI_FAKEFB=screen.raw PIXI_BOOKS=books qemu-arm-static ./init
# or do: PIXI_FAKEFB=screen.raw PIXI_OPEN="books/Schuld und Sühne.pdf" PIXI_MENU=1 qemu-arm-static ./init
python3 -c "from PIL import Image; Image.frombytes('RGBA', (800, 1280), open('screen.raw', 'rb').read(), 'raw', 'BGRA').save('screen.png')"
```

<p align="center">
  <img src="images/reader-menu.png" width="250"><br>
  <i>Book with the menu open</i>
</p>

### 4.6 Device features (v0.10-v0.27)

From v0.10 on, the tablet starts into a library with folders and thumbnails instead of directly into a book. From v0.19 on, folders and books can be managed with my own on-screen keyboard, and from v0.23 on there is a search.

<p align="center">
  <img src="images/library.png" width="250">
  <img src="images/settings.png" width="250">
  <img src="images/library-select.png" width="250"><br>
  <i>Library, quick settings, selecting files</i>
</p>

#### 4.6.1 Charging while powered off (v0.10)

When I plugged the powered-off tablet into the charger, the Alcatel logo appeared and then the reader instead of a charging screen. When the charger is plugged in, the bootloader starts the `boot` partition completely normally and only tells the kernel the boot mode. Under Android, the charging animation was the job of the ramdisk, which I replaced. The kernel provides the mode in sysfs:

```
/sys/class/BOOT/BOOT/boot/boot_mode      0 = normal start, 8 = charging while powered off
```

So `init` has to read `boot_mode` first. If it is `8`, it only shows a large battery indicator (from `/sys/class/power_supply/battery/capacity` and `status`). The kernel handles the charging itself.

#### 4.6.2 microSD card (v0.11)

Because of the worn-out eMMC, the books belong on a microSD card (FAT32, at most 32 GB, this kernel cannot do exFAT). Without a card reader, I first filled the card via TWRP:

```powershell
.\adb shell mount | findstr mmcblk1
# /dev/block/mmcblk1p1 on /external_sd type vfat (... codepage=437,iocharset=iso8859-1 ...)
```

With `iocharset=iso8859-1`, umlauts in file names get mangled. So remount with UTF-8:

```powershell
.\adb shell "umount /external_sd && mount -t vfat -o utf8,shortname=mixed /dev/block/mmcblk1p1 /external_sd"
.\adb push "C:\...\book.pdf" /external_sd/
.\adb shell sync
```

In my own system there is again no `devtmpfs`, so `init` looks for the card itself: it checks `/sys/block` for `mmcblk1`, reads major and minor from `/sys/block/mmcblk1/mmcblk1p1/dev`, creates the device node with `mknod` and mounts it as `vfat` with `utf8`. It notices whether a card was inserted or removed by regularly checking `/sys/block`.

#### 4.6.3 USB option (v0.21)

The detour via TWRP was cumbersome. The Android USB gadget driver is present and is controlled only via sysfs:

```
/sys/class/android_usb/android0/enable                  <- 0
/sys/class/android_usb/android0/functions               <- mass_storage
/sys/class/android_usb/android0/f_mass_storage/lun/file <- /dev/block/sdcard
/sys/class/android_usb/android0/enable                  <- 1
```

These are exactly the writes `init` does when I tap "USB connection" in the menu (before that, it unmounts the SD card so that two systems do not write to it at the same time). On the PC the card appears as a normal drive. If the PC ejects the drive, the `lun` file becomes empty and `init` mounts the card again.

#### 4.6.4 Clean shutdown (v0.27)

On USB access, Windows reported "Scan and fix drive". The card had never been unmounted cleanly, because I always switched the tablet off hard with a long button press. Now a short press on power turns the screen off and on, and a long one shows "Power off?". When powering off, `init` does what an operating system normally does: `sync`, unmount the SD card and `/data`, and then `reboot(RB_POWER_OFF)`.

---

### 4.7 Custom boot logo (v0.28)

The Alcatel logo at power-on comes from the bootloader, before the kernel, from the `logo` partition. This is the only change outside of `boot`, and a mistake here could break booting. That is why I proceeded in four steps.

1. Reading (three times, because of the eMMC): according to `/proc/dumchar_info`, the partition is at offset 0x6400000 (= sector 204,800) and is 3 MB (= 6144 sectors) in size:

```powershell
.\adb shell "dd if=/dev/block/mmcblk0 of=/tmp/logo1.bin bs=512 skip=204800 count=6144"
.\adb pull /tmp/logo1.bin C:\pixi-backup\logo\          # same for logo2.bin, logo3.bin
Get-FileHash C:\pixi-backup\logo\*.bin -Algorithm MD5
# all three: 6E2C0A45303B3FDB4BB6FEA473C0CFB2
```

2. Decoding the format: there was the same 512-byte MTK header as in the boot image, this time with the name `LOGO`. It is followed by a count (39), a total size and a table with 39 offsets. A zlib stream starts at each offset. Unpacked, each image is exactly 800 x 1280 x 4 bytes (raw BGRA pixels). Images 0, 1 and 38 are the logo, the rest is the charging animation.

For this I wrote `logotool.py`. The most important test: the tool has to take the original partition apart and put it back together **byte for byte identical** (`logotool.py rebuild`). Only then do I trust that I have understood the format. The new logo only replaces the three logo images, everything else stays original byte for byte:

```bash
python3 logotool.py info logo1.bin
python3 logotool.py rebuild logo1.bin rebuilt.bin && cmp logo1.bin rebuilt.bin
python3 logotool.py replace logo1.bin logo_neu.bin 0,1,38 new_logo.png
```

3. Testing the rescue path: if the tablet no longer gets to fastboot with the new logo, only BROM mode is left. That had failed at first because of the missing preloader (4.2.5), but I have it by now (`boot0.bin`). So:

```powershell
python mtk.py ro 0x6400000 0x300000 C:\pixi-backup\logo\logo_brom.bin `
       --preloader C:\pixi-backup\twrp\boot0.bin --serialport COM3
```

This time the RAM was set up correctly (`M_EXT_RAM_RET : 0`, `M_EXT_RAM_SIZE : 0x40000000`, i.e. 1 GB), but the process got stuck twice at `DALegacy - Uploading stage 2...`. My guess was that the Windows serial driver cannot cope with the large data blocks. A second attempt with the Linux VM failed at the passthrough as before.

So the only option left was to set up a real Linux. I created an Ubuntu live stick (Rufus) and checked the BitLocker status with `manage-bde -status C:` beforehand (so that booting from the stick does not trigger a recovery prompt):

```bash
cp /cdrom/pixi/boot0.bin /cdrom/pixi/logo1.bin .      # copied onto the stick beforehand
sudo systemctl stop ModemManager
sudo venv/bin/python3 mtk.py ro 0x6400000 0x300000 logo_brom.bin --preloader boot0.bin
# hold volume up and plug in the tablet
```
```
Uploading stage 2...  100.0%  Stage 2: (0x388C4/0x388C4)
Successfully uploaded stage 2
Reconnecting to stage2 with higher speed
Progress 100.0%  Read: (0x300000/0x300000), 5.24 MB/s
Dumped offset 0x6400000 with length 0x300000 as logo_brom.bin.
```
```bash
md5sum logo_brom.bin        # 6e2c0a45303b3fdb4bb6fea473c0cfb2
cmp logo_brom.bin logo1.bin && echo IDENTICAL      # IDENTICAL
```

So under a real Linux, mtkclient works completely. That means I can write back any partition via BROM even if neither fastboot nor recovery starts.

4. Flashing: I wrote it via TWRP with `dd`, because there I can compute checksums before and after:

```powershell
Get-FileHash C:\pixi-backup\logo\logo_neu.bin -Algorithm MD5
# BA5FC977B7B936C33D4BAE55C106A6E1
.\adb push C:\pixi-backup\logo\logo_neu.bin /tmp/
.\adb shell md5sum /tmp/logo_neu.bin   # ba5fc977...
.\adb shell "dd if=/tmp/logo_neu.bin of=/dev/block/mmcblk0 bs=512 seek=204800 count=6144 conv=fsync"
.\adb shell sync
.\adb shell "dd if=/dev/block/mmcblk0 bs=512 skip=204800 count=6144 2>/dev/null | md5sum"   # ba5fc977...
```

Since then the tablet boots with my own logo.

<p align="center">
  <img src="images/bootlogo.png" width="250"><br>
  <i>The new boot logo</i>
</p>

---

### 4.8 More formats and text editor (v1.1-v1.6)

MuPDF can do more than PDF. With little effort, images and CBZ (v1.1) as well as EPUB and TXT (v1.4) were added. For TXT files I built a simple editor with an on-screen keyboard (v1.5: placing the cursor and creating new notes, selecting and copy/paste were added in v1.8). With that, the reader was complete at version 1.6.

<p align="center">
  <img src="images/editor.png" width="250"><br>
  <i>Text editor</i>
</p>

---

### 4.9 Audio (v1.7)

Audio was the part where I had to learn the most about the device, because there is no documented interface. I tested everything first in TWRP with small, statically linked test programs that I copy to `/tmp` via ADB. That way the actual system stays untouched until something works.

#### 4.9.1 No ALSA device

```powershell
.\adb shell
```
```sh
ls -l /dev/snd            # only "timer"
cat /proc/asound/cards    # no soundcards
cat /proc/asound/pcm      # empty
uname -a                  # Linux localhost 3.10.54+ #1 SMP PREEMPT ... armv7l
ls /dev | grep -i -E "eac|aud|snd|spk|i2s|afe"      # eac, snd
ls -l /dev/eac            # crw-rw---- root audio 10, 45
cat /proc/devices         # 10 misc, 14 sound, 116 alsa, 235 camera-isp, 236 kd_camera_hw ...
```

ALSA is present in the kernel, but without a sound card. The device `/dev/eac` stood out. Searching for this name led to the kernel source of a closely related Alcatel tablet with the same chip ([mt8127/android_kernel_alcatel_ttab](https://github.com/mt8127/android_kernel_alcatel_ttab)). There, under `drivers/misc/mediatek/sound/mt8127/`, is the responsible driver (`AudDrv_Kernel.c`, `AudDrv_ioctl.h`, `AudDrv_Afe.h`, `AudDrv_Ana_6323.h`).

MediaTek uses its own old audio driver here instead of ALSA. It can do little:

- `ioctl`s to read and write single registers of the audio block in the SoC ("AFE") and of the codec, which sits in the MT6323 power management chip ("ANA"), as well as for clocks, for a buffer in the audio SRAM and for the speaker amplifier
- `write()` pushes samples into the playback buffer
- `read()` fetches recorded samples

The actual logic, which registers in which order, is not in the kernel but in Android's proprietary audio HAL in user space.

#### 4.9.2 A kernel crash from just reading

The driver offers a status page. The attempt to read it:

```sh
cat /proc/audio
```

The tablet froze and rebooted. To see how far the kernel got, I let the log run live in a second window and triggered it again:

```powershell
.\adb shell cat /proc/kmsg       # window 2, keeps running until the crash
```

The last lines before the freeze:

```
+AudDrv_Clk_On
[clkmux_enable_op]: mux->name=MT_MUX_AUDINTBUS
[clkmux_enable_op]: mux->name=MT_MUX_AUDIO
```

So the kernel hangs at the first register access of the status page to the audio block. That left open whether every register access freezes the device or only this page.

#### 4.9.3 Test program `audprobe`

The first test program only reads, step by step, with an output before each step and a one-second pause. If the device freezes, I know at which step.

```powershell
.\adb push audprobe /tmp/
.\adb shell chmod 755 /tmp/audprobe
.\adb shell /tmp/audprobe
```

| Step | Access | Result |
|---|---|---|
| 1 | open `/dev/eac` | ok |
| 2 | codec in the PMIC: chip ID (0x100), `AUDTOP_CON0` (0x700) | `0x2023` (= MT6323), `0x6012` |
| 3 | audio block in the SoC: `AUDIO_TOP_CON0` (0x0), `AFE_DAC_CON0` (0x10) | `0x60004000`, `0` |
| 4 | done | no crash |

So register accesses through the `ioctl`s are possible without freezing the device. Only the status page `/proc/audio` is the problem, and I have avoided it since.

#### 4.9.4 Power-up sequences

To produce a sound, many registers have to be set in the right order. That is not in the kernel, and there is no datasheet.

So I extracted the sequences from Android's audio HAL. My own system image is unreliable because of the defective eMMC, but the stock system of the related tablet (same SoC, same PMIC) is on GitHub. I only need a single file from it:

```bash
git clone --depth 1 --filter=blob:none --no-checkout https://github.com/mt8127/ttab-system
cd ttab-system
git checkout HEAD -- system/lib/hw/audio.primary.mt8127.so

arm-linux-gnueabihf-objdump -T system/lib/hw/audio.primary.mt8127.so | c++filt | grep -E "AnalogOpen|SetAnalogReg|SetAfeReg"
arm-linux-gnueabihf-objdump -d system/lib/hw/audio.primary.mt8127.so > full.dis
```

The library still contains its C++ symbol names. Interesting are `AudioPlatformDevice::AnalogOpen`, `AudioMachineDevice::AnalogOpen` and the functions of `AudioDigitalControl`. In the end they always call `SetAnalogReg(address, value, mask)` or `SetAfeReg(address, value, mask)`, and those are the register `ioctl`s of the kernel driver.

Reading thousands of lines of ARM assembly by hand would be too much. So I used a small Python script (`ann.py`, about 35 lines): it goes through the disassembly of a function, remembers which constants are loaded into the registers r0-r3 (`mov`, `movw`/`movt`, `ldr` from the literal pool) and prints a line for every call to `SetAnalogReg`/`SetAfeReg` and for every `usleep`:

```
a0cc8 ANA_SET(0x10c,0x100,0x100)
a0cf0 ANA_SET(0x4024,?,0xffff)
a0d04 ANA_SET(0x4002,?,0xf)
a0d20 ANA_SET(0x4000,0x1,0x1)
```

Excerpt from `AudioPlatformDevice::AnalogOpen`: address in the code, then register, value and mask. A `?` means that the value is only computed at runtime, for example from the sample rate.

The register names come from the kernel's header files. I read the internal routing matrix from a table in the HAL and checked it against the table in the kernel source.

#### 4.9.5 Test program `audtest`

The second test program plays a 440 Hz tone for three seconds. The sequence as I reconstructed it from the HAL:

| # | Step | Accesses (shortened) |
|---|---|---|
| 1 | Turn on clocks | ioctl `AUD_SET_CLOCK` (0x51), `AUD_SET_26MCLOCK` (0x52), `AUD_SET_ANA_CLOCK` (0x55) |
| 2 | Allocate and start the playback buffer | ioctl `ALLOCATE_MEMIF_DL1` (0x10, 16 KB), `START_MEMIF_TYPE` (0x20) |
| 3 | Sample rate and routing | AFE 0x014: rate index 10 (48 kHz); 0x024 bit 21 (I05->O03), 0x028 bit 6 (I06->O04) |
| 4 | Interrupt every 1024 samples | AFE 0x3A0, 0x3AC |
| 5 | Prefill the buffer | `write()` |
| 6 | Digital part in the PMIC | ANA 0x010C, 0x4024, 0x4002, 0x4016 (toggle a bit = apply settings), 0x4000 |
| 7 | DAC path in the SoC | AFE 0x108 = 0x83001802, 0x10C = 0xF74F0000, 0x034, 0x124, then 0x010 \|= 3 (playback + AFE on) |
| 8a | Headphone amplifier | ANA 0x070C = 0xF7F2, 0x0700, 0x070A = 0x0014, 0x0708 = 0x007C, wait 10 ms, 0x070C = 0xF5BA, 0x070A = 0x2214 |
| 8b | Speaker (class D in the PMIC) | ANA 0x070E, 0x070C, 0x0052, 0x006A, then ioctl `SET_SPEAKER_ON` (0xA1) |
| 9 | Write samples | `write()` in a loop |
| 10 | Turn everything off in reverse order | |

```powershell
.\adb push audtest /tmp/
.\adb shell chmod 755 /tmp/audtest
.\adb shell /tmp/audtest hp       # headphones
.\adb shell /tmp/audtest spk      # speaker
```

Both worked on the first try: a clean tone from headphones and speaker. Whether headphones are plugged in is shown by `/sys/class/switch/h2w/state` (0 or 1).

#### 4.9.6 Integration into the reader (v1.7)

In the reader, playback runs in its own thread: it decodes and writes to `/dev/eac`, while the UI only sends commands (play, pause, seek, stop) and reads the state. Small single-file libraries (minimp3, dr_wav, stb_vorbis) serve as decoders, later FFmpeg in addition.

<p align="center">
  <img src="images/audio.png" width="250"><br>
  <i>Audio player</i>
</p>

Then the first bug showed up. In the reader there was no sound, but in TWRP there was. The program ran and showed the time, but stayed silent. In my own system, `/dev/eac` did not exist at all. The stock kernel has no `devtmpfs`, and in TWRP its `ueventd` creates the device node, but in my system nobody does. Solution (v1.7.1): `init` reads major and minor from `/sys/class/misc/eac/dev` and creates the node itself. In addition there is a small log that can be read via TWRP:

```powershell
.\adb shell cat /data/pixi-audio.log
```

Second bug: at the end of a song, the play button led to "file cannot be opened". The cause was an `snprintf` where source and destination were the same buffer, which is undefined behavior and emptied the file path. So: copy the path into a local variable first.

Finally, when two commands came in quick succession (e.g. switching tracks and playing right away), one command got lost, because there was only one command slot between the UI and the audio thread. So I added a small queue.

---

### 4.10 Video (v1.9)

I use FFmpeg for media. I cannot use a hardware decoder, because MediaTek's decoder again depends on Android libraries. I built FFmpeg as small as possible: static, only the necessary containers and codecs, with NEON optimization (`build-ffmpeg.sh`, appendix C):

```bash
git clone --depth 1 --branch n7.1 https://github.com/FFmpeg/FFmpeg ~/Projekte/ffmpeg-src
cd ~/Projekte/ffmpeg-src
./configure --prefix=$HOME/Projekte/ffmpeg-arm \
    --enable-cross-compile --arch=arm --cpu=cortex-a7 --target-os=linux \
    --cross-prefix=arm-linux-gnueabihf- --enable-neon --enable-vfpv3 --enable-thumb \
    --enable-static --disable-shared --disable-programs --disable-doc --disable-network \
    --disable-autodetect --disable-everything \
    --enable-protocol=file \
    --enable-demuxer=mov,matroska,avi,mpegts,... \
    --enable-decoder=h264,mpeg4,h263,mpeg1video,mpeg2video,mjpeg,aac,mp3,ac3,flac,opus,vorbis,... \
    --enable-small
make -j$(nproc) && make install
```

`build.sh` additionally links `-lavformat -lavcodec -lswscale -lswresample -lavutil` and strips the symbol table with `-s`. The finished `init` is about 7.4 MB and, together with the kernel, still fits into the 16 MB partition.

The audio track is played by the existing audio engine. Its playback position is the clock: decoded position minus what is still waiting in the audio SRAM. A separate video thread decodes only the video track and waits with each frame until the audio clock has reached its timestamp. Frames that are finished too late are skipped. The finished frame lands in one of two framebuffer-sized buffers, and the main thread copies it to the screen and draws the controls on top. If a video has no audio track, the audio engine runs with silence so that there is still a clock.

As a side effect, the audio player now also plays M4A/AAC, FLAC and Opus via FFmpeg, and sample rates that the DAC cannot handle directly are converted to 48 kHz.

<p align="center">
  <img src="images/video.png" width="500"><br>
  <i>Video in landscape</i>
</p>

---

### 4.11 Voice memos (v1.10)

I read the sequences from the HAL using the same method. The test program `mictest` records for four seconds, shows the levels of both channels, saves a WAV file and plays it back through the speaker.

```powershell
.\adb push mictest /tmp/
.\adb shell chmod 755 /tmp/mictest
.\adb shell /tmp/mictest
#   192000 frames. Level left: peak 108, avg 102 | right: peak 76, avg 71
```

With the HAL's default values only a DC offset came in, no signal. The HAL knows several inputs (built-in microphone and headset), and which one belongs to this device is not clear from it. So I added the input selection as a parameter and simply tried them out:

```powershell
.\adb shell /tmp/mictest 4 4      # 4 seconds, input select 4
#   192000 frames. Level left: peak 109, avg 102 | right: peak 8336, avg 179
.\adb pull /tmp/mic.wav
```

Result: the built-in microphone is on the second ADC channel (right) with input select 4 (PMIC register 0x0702, bits 7-4).

The voice memo feature in the reader builds on this: recording is done at 48 kHz stereo, and only the right channel is saved as a 16 kHz mono WAV (three values averaged each time). The first test was very quiet. With post-processing: a high-pass filter removes the DC offset of the ADC, the first 0.2 seconds (power-on click) are discarded, and when saving, the recording is amplified (up to a factor of 48) so that the loudest point is just below full scale.

---

### 4.12 Camera (work in progress)

The camera is the hardest part: MediaTek does not use V4L2. The kernel only contains thin drivers, and the entire logic lives in Android libraries (`libcamdrv.so`, `libimageio_plat_drv.so`). My approach was the same as for audio: small steps with as little risk as possible, each with its own test program that saves all register values beforehand and writes them back at the end.

#### 4.12.1 Exploration

```powershell
.\adb shell ls /proc/driver                       # camsensor, camio_reg, isp_reg, ...
.\adb shell "ls -l /dev | grep -i -E 'cam|isp|kd_|m4u|ion'"
#   camera-isp (235), camera-pipemgr (232), camera-sysram (234), kd_camera_hw (236), ion (10,62)
.\adb shell "grep -i -E 'ov[0-9]+.*(init|open)|gc[0-9]+.*(init|open)|sensorinit' /proc/kallsyms"
#   OV5670Open, OV5670_MIPI_RAW_SensorInit, OV2680Open, OV2680MIPISensorInit, kdGetSensorInitFuncList
```

The kernel symbols show that an OV5670 (rear camera, 5 MP) and an OV2680 (front camera, 2 MP) are installed. The `ioctl`s of the sensor driver (`/dev/kd_camera_hw`, magic `'i'`) are in the kernel source of the related tablet.

#### 4.12.2 Step 0: Do the sensors answer?

`camprobe` selects the sensor drivers one after another and asks via `CHECK_IS_ALIVE` whether the sensor returns its ID over I2C. Result: no answer, and in the kernel log `I2C send failed` and `Read Sensor ID Fail = 0x0000`.

A camera sensor only answers once it gets a clock (MCLK) from the SoC, and under Android that is turned on by the HAL, not by the kernel. So: disassemble `libcamdrv.so` and look at what `SeninfDrvImp::setTg1PhaseCounter` writes into the registers. The registers of the camera block can be reached via `mmap` on `/dev/camera-isp`.

`camprobe2` set these clock registers and still got no answer:

```
MCLK on: TOP=00000400 TG1_PH_CNT=20000001 TG1_SEN_CK=00010001
Main camera (rear)     driver 0: no answer
```

On a second reading (also of `SeninfDrvImp::init` and the caller in the sensor HAL), I found three differences from my program:

1. The clock source is first set to 48 MHz via an `ioctl` of the ISP driver (`ISP_SENSOR_FREQ_CTRL`), and the 24 MHz sensor clock is derived from that by division.
2. Bit 31 in the phase counter register turns the counter on in the first place. Mine had `0x20000001`, the correct value is `0xA0000001`.
3. The pin GPIO119 has to be switched to the "camera clock" function.

`camprobe3` with these three corrections:

```
before:   IMG10=aaaaaaaa TOP=00000000 PH_CNT=00000000 ...
MCLK on:  IMG10=aaaa8aaa TOP=00000400 PH_CNT=a0000001 SEN_CK=00010001 SEN_MODE=00000001 GPIO770=00001012
Main camera (rear)     driver 0: ANSWERS
Front camera           driver 1: ANSWERS
```
```powershell
.\adb shell "dmesg | grep -i -E 'I2C send|Sensor ID|No Sensor|senFreq' | tail -20"
#   [OV5670Raw] Sensor ID = 0x5670
```

#### 4.12.3 Step 1: Sensor into preview mode

`camstream` opens the sensor through the kernel driver (power on, initialization registers), starts the "preview" scenario and reads the sensor's register 0x0100, which switches streaming on and off:

```powershell
.\adb shell /tmp/camstream           # OV5670: ID registers 56 70, streaming 0 before, 1 after
.\adb shell /tmp/camstream front     # OV2680: ID registers 26 80, streaming 1
```

Both sensors are streaming.

#### 4.12.4 Step 2: Do the frames arrive at the chip?

Now the receiver in the SoC has to be set up: the analog MIPI interface including calibration and the sensor interface (CSI-2). The register sequences again come from `libcamdrv.so`. The check works without memory access: the receiver has counters and status registers that show whether packets are arriving. Three versions (`camseninf` 1-3) with a total of seven variants for lane count and timing always showed the same thing: calibration fine, the lane state machine moves, but frame size 0, so not a single packet.

The decisive hint came from a register of the sensor itself: 0x4800 is set to `0x4C`, which means that the OV5670 sends with a continuous clock. A MIPI receiver, however, synchronizes on the transition of the clock lane from the idle state into high-speed mode. If I only turn on the receiver while the sensor is already sending, it never sees this transition. So the register values were right, only the order was wrong.

`camseninf4` sets up the receiver first and only then starts the preview:

```
A: receiver first, then preview (original values)
   int=... short=00050000 ... 000d0000  hcnt=000003cc  s2c=051003cc
   <== packets are arriving!
```

`0x3CC` is 972 lines, `0x510` is 1296 columns: the preview frame of the OV5670 (1296 x 972) arrives at the chip completely. My guess that the lane mask had to be changed was wrong: with the HAL's original values it works, and with my "corrections" wrong frame widths came out.

#### 4.12.5 What is missing

The next step would be to have the frames written into memory (DMA) and then compute a photo from the raw data. I have already decoded the registers for the size and format of the output from `libimageio_plat_drv.so`. Still open is the large configuration function of the image processor (about 5000 instructions) and above all the memory address: the image processor writes directly into RAM, and a wrong address crashes the system. The safe way goes through the kernel's memory management for multimedia hardware (M4U).

---

### 4.13 Screenshots and SD card (v1.11-v1.12)

For the pictures in this report I needed a screenshot function. Pressing power and volume up at the same time makes `init` read the framebuffer and save it as a PNG with MuPDF in the library folder "Screenshots". In landscape the picture is rotated so that it is upright. So that the volume does not go up with every screenshot, the volume up key waits 150 ms to see whether power follows.

While doing this I noticed a few bugs, which I fixed:

- Very long words in TXT and EPUB files were cut off at the edge.
- Two fingers on a video turned the screen white, because the zoom gesture was active there too. It now only works while reading.
- The About page was cut off in landscape.

Also, screenshots and new notes ended up in the internal storage, which the PC cannot see over USB. Since v1.12, all new files and folders go to the SD card if one is inserted. "Move" now also brings existing internal files onto the card.

---

## 5 Final state

**What the system can do (version 1.12):**

| Area | State |
|---|---|
| Boot | power on -> own boot logo -> Pixi-Reader (my own `init` runs about 2 seconds after the kernel starts) |
| Documents | PDF, EPUB, TXT, CBZ, images; portrait and landscape, zoom, reading position per book |
| Library | folders, rename, move, delete, search, on-screen keyboard, German/English |
| Text editor | create and edit TXT files, select, copy/paste |
| Audio | MP3, WAV, OGG, M4A/AAC, FLAC, Opus; speaker and headphones; playback continues while reading |
| Video | MP4/MOV, MKV, AVI, MPEG-TS, MPEG, FLV; H.264, MPEG-4, MPEG-1/2; software decoding, picture synchronized to the sound |
| Recording | voice memos via the built-in microphone (WAV, 16 kHz mono) |
| Storage | internal storage (`/data`), microSD (FAT32), USB mass storage to the PC |
| Power | battery indicator, brightness, screen off/on, clean shutdown, charging screen while powered off |
| Screenshots | power + volume up, PNG in the folder "Screenshots", portrait and landscape |
| Camera | sensors detected and in preview mode, frames arrive at the chip, no photo yet |

<p align="center">
  <img src="images/about.png" width="250"><br>
  <i>About page with the version number</i>
</p>

The development cycle:

```
1. edit init.c
2. test on the PC:   PIXI_FAKEFB=screen.raw ... qemu-arm-static ./init    (view the image as PNG)
3. tablet:           volume up + power -> "Fastboot", then plug in the cable
4. PC (WSL):         ./build.sh flash
5. unplug the cable, switch the tablet on
```

For hardware experiments (audio, microphone, camera), on the other hand: boot the tablet into TWRP, plug in the cable only afterwards, copy the test program to `/tmp` with `adb push`, `chmod 755`, run it, and look at `dmesg` if needed. Only what works there goes into `init.c`.

---

## 6 Lessons learned

After the kernel, an operating system needs surprisingly little: a single program as PID 1 is enough if it creates device nodes, mounts file systems, handles buttons and shuts down cleanly. The kernel provides almost everything else through files in `/proc`, `/sys` and `/dev`, from the battery to the USB mode. On Android devices, however, a large part of the actual driver logic is not in the kernel but in proprietary libraries. Anyone who wants to do without Android has to reconstruct this logic and expect undocumented quirks of the manufacturer.

From an IT security point of view, the unprotected BROM is the most interesting part (`SBC`, `SLA` and `DAA` are off). Anyone holding the tablet can read and write the entire flash with freely available software, regardless of screen lock or locked bootloader. The protection that `fastboot oem unlock` provides by wiping the user data can be bypassed this way, and the data would only be protected by encryption. The vendor drivers are an attack surface of their own as well. They give direct access to hardware registers, and even a plain read access to `/proc/audio` brings the kernel to a halt. On the PC side, being careful paid off: for every step there was a clean way, without drivers from unclear sources and without turning off Windows protection features.

---

## 7 Open points

- **Camera, steps 3 and 4:** have the frames written to memory via DMA (safe address allocation via M4U, remaining configuration of the image processor) and compute a color image from the raw data. A possible intermediate step would be to read out the registers of the image processor under a running original Android and compare them with my values.
- **Front camera:** answers and streams, but the receiver path is so far only set up for the rear camera.
- **Hardware video decoding:** not planned, software decoding was enough in my tests.

---

## 8 Use of AI

This was my first project of this kind, and at the beginning I knew little about MediaTek, bootloaders and kernel interfaces. AI (Claude Opus 5.5) was a big help: with research and finding sources, with analyzing logs and disassembly, which were often hundreds of lines long, and with writing the small analysis scripts. It also helped intensively with `init.c` and especially with the test programs, and the comments in the code were written entirely by it. I ran and tested everything on the tablet myself, and I also decided what to risk. When something did not work, I went through the output with the AI until it was clear what the cause was.

The AI checked the original German report for grammar, spelling and commas, improved the wording in places and cross-checked values such as partition offsets. This English version was translated entirely by the AI. The report was almost more work than the project anyway.

---

## 9 Appendix

### A Partition table

Sizes from `fastboot getvar all`. The offsets are summed up from the sizes. The values for `boot`, `logo` and `custom` match `/proc/dumchar_info` and the backup. The preloader is not here but in the boot area `mmcblk0boot0`.

| Partition | Offset in `mmcblk0` | Size | | Device node |
|---|---|---|---|---|
| `mbr` | 0x00000000 | 0x80000 | 0.5 MB | - |
| `ebr1` | 0x00080000 | 0x80000 | 0.5 MB | - |
| `pro_info` | 0x00100000 | 0x1000000 | 16 MB | - |
| `nvram` | 0x01100000 | 0x1800000 | 24 MB | - |
| `protect_f` | 0x02900000 | 0xA00000 | 10 MB | `mmcblk0p2` |
| `protect_s` | 0x03300000 | 0xA00000 | 10 MB | `mmcblk0p3` |
| `seccfg` | 0x03D00000 | 0x20000 | 128 KB | - |
| `uboot` (lk) | 0x03D20000 | 0x60000 | 384 KB | - |
| **`boot`** | 0x03D80000 | 0x1000000 | 16 MB | - |
| **`recovery`** | 0x04D80000 | 0x1000000 | 16 MB | - |
| `sec_ro` | 0x05D80000 | 0x600000 | 6 MB | `mmcblk0p4` |
| `misc` | 0x06380000 | 0x80000 | 0.5 MB | - |
| **`logo`** | 0x06400000 | 0x300000 | 3 MB | - |
| `ebr2` | 0x06700000 | 0x80000 | 0.5 MB | - |
| `custom` | 0x06780000 | 0x64000000 | 1600 MB | `mmcblk0p5` |
| `expdb` | 0x6A780000 | 0xA00000 | 10 MB | - |
| `tee1` | 0x6B180000 | 0x500000 | 5 MB | - |
| `tee2` | 0x6B680000 | 0x500000 | 5 MB | - |
| `system` | 0x6BB80000 | 0x2BC00000 | 700 MB | `mmcblk0p6` |
| `cache` | 0x97780000 | 0x10000000 | 256 MB | `mmcblk0p7` |
| `userdata` | 0xA7780000 | (rest, about 12.7 GB) | | `mmcblk0p8` |

Changed by me: `boot` (own system), `recovery` (TWRP), `logo` (own logo), `misc` (zeroed), `cache` and `userdata` (newly formatted). All other partitions are in their original state.

### B Backups and checksums

| File | Content | Size (bytes) | MD5 |
|---|---|---|---|
| `boot0.bin` | eMMC boot area 1 (preloader) | 4,194,304 | `793528140f377c4325c83533541780ed` |
| `boot1.bin` | eMMC boot area 2 | 4,194,304 | `b5cfa9d6c8febd618f91ac2843d50a1c` |
| `user_head.bin` | `mmcblk0` from 0 to 0x6780000 (everything before `custom`, incl. nvram, lk, boot, logo) | 108,527,616 | `349aebe4e8fc843c77edf91d081c4404` |
| `protect_f.img`, `protect_s.img` | p2, p3 | 10,485,760 each | identical on tablet and PC |
| `sec_ro.img` | p4 | 6,291,456 | identical on tablet and PC |
| `custom_final.img` | p5, majority vote from 3 dumps | 1,677,721,600 | 774 blocks without majority (see `.bad.txt`) |
| `android_final.img` | p6, majority vote from 3 dumps | 734,003,200 | 202 suspicious blocks |
| `logo1.bin` | original logo partition | 3,145,728 | `6e2c0a45303b3fdb4bb6fea473c0cfb2` |
| `logo_neu.bin` | logo partition with my own logo | 3,145,728 | `ba5fc977b7b936c33d4bae55c106a6e1` |
| `stock-boot.img` | original boot image (way back) | 16,777,216 | - |

### C Scripts

The scripts are shown here exactly as they are in the project.

**`mtkhdr.py`** (puts the 512-byte MTK header in front of the kernel or ramdisk):

```python
#!/usr/bin/env python3
"""mtkhdr.py NAME INPUT OUTPUT: prepends a 512-byte MediaTek header to INPUT."""
import struct, sys

name, src, dst = sys.argv[1], sys.argv[2], sys.argv[3]
data = open(src, "rb").read()
hdr = struct.pack("<II32s", 0x58881688, len(data), name.encode())  # magic, size, name
hdr += b"\xff" * (512 - len(hdr))
open(dst, "wb").write(hdr + data)
```

**`build.sh`** (builds the boot image and flashes it on request):

```bash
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
```

**`build-ffmpeg.sh`** (small static FFmpeg library for ARMv7 with NEON):

```bash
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
```

Further tools: `majority.py` (majority vote over several dumps, 4.3.5), `logotool.py` (take the logo partition apart and put it back together byte for byte identical, 4.7), `ann.py` (extract register accesses from the disassembly of the HAL, 4.9.4).

### D Kernel interfaces used

| Purpose | Interface |
|---|---|
| Screen | `/dev/graphics/fb0` (29:0), 800 x 1280, BGRA, 3200 bytes/line; `FBIOPAN_DISPLAY` |
| Brightness | `/sys/class/leds/lcd-backlight/brightness` (0-255) |
| Touch | `/dev/input/event3` (`mtk-tpd`, Goodix GT9xx), multitouch protocol A |
| Enabling touch | mount `/data`, then write `1` to `/sys/class/misc/tp_cfg/cfg_load_enable` |
| Buttons | input device with `KEY_POWER`, `KEY_VOLUMEUP`, `KEY_VOLUMEDOWN` (button driver `mtk-kpd`) |
| Battery | `/sys/class/power_supply/battery/capacity`, `.../status` |
| Boot mode | `/sys/class/BOOT/BOOT/boot/boot_mode` (0 = normal, 8 = charging while powered off) |
| Internal storage | `mmcblk0p8` (179:8) -> `/data`, ext4; `mmcblk0p7` (179:7) -> `/cache` |
| microSD | `/sys/block/mmcblk1/mmcblk1p1/dev` -> `mknod` -> `mount -t vfat -o utf8` |
| USB mass storage | `/sys/class/android_usb/android0/{enable,functions,f_mass_storage/lun/file}` |
| Audio | `/dev/eac` (misc 10:45, number from `/sys/class/misc/eac/dev`); ioctl magic `'C'`; `write()`/`read()` |
| Headphones | `/sys/class/switch/h2w/state` |
| Camera | `/dev/kd_camera_hw` (ioctl magic `'i'`), `/dev/camera-isp` (`mmap` of the registers from 0x15000000) |
| Kernel log | `/dev/kmsg` (write), `klogctl()` (read), `/proc/last_kmsg` (log of the previous boot) |
| Power off | `sync`, `umount`, `reboot(RB_POWER_OFF)` |

### E Buttons and modes of the tablet

| Action | Result | USB ID |
|---|---|---|
| Power | normal boot -> Pixi-Reader | - |
| Power + volume up (while running) | screenshot | - |
| Volume up + power when switching on | boot menu: Recovery (TWRP) / Fastboot / Normal (volume up = next, volume down = confirm) | Fastboot: `0BB4:0C01` |
| Volume down + power, or volume down while plugging in | MTK factory mode (Chinese menu) | - |
| powered off, hold volume up, plug in the cable | BROM mode (for mtkclient) | `0E8D:0003` |
| powered off, plug in the cable | preloader for a moment, then charging mode | `0E8D:2000` |

For fastboot and TWRP, only plug in the cable once the respective mode is running.

### F Software and sources used

- mtkclient: <https://github.com/bkerler/mtkclient>
- UsbDk: <https://github.com/daynix/UsbDk>
- Android Platform-Tools (adb, fastboot) and Google USB Driver: <https://dl.google.com/android/repository/platform-tools-latest-windows.zip>, <https://dl.google.com/android/repository/usb_driver_r13-windows.zip>
- TWRP 3.0.2.0 (no touch) for the Pixi 3 (8): XDA forum, thread "Alcatel OneTouch Pixi 3 (8) WiFi [Model 8070 mt8127] Custom Recovery TWRP 3.0.2.0"
- abootimg (Ubuntu package), QEMU (`qemu-arm-static`), `gcc-arm-linux-gnueabihf`
- MuPDF 1.24.10: <https://github.com/ArtifexSoftware/mupdf>
- FFmpeg 7.1: <https://github.com/FFmpeg/FFmpeg>
- minimp3: <https://github.com/lieff/minimp3>, dr_wav: <https://github.com/mackron/dr_libs>, stb_vorbis: <https://github.com/nothings/stb>
- Kernel source of a related MT8127 tablet: <https://github.com/mt8127/android_kernel_alcatel_ttab>
- Stock system of that tablet (for the audio and camera libraries): <https://github.com/mt8127/ttab-system>
