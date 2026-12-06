# Pixi-Reader: ein eigenes Minimal-Betriebssystem für das Alcatel OneTouch Pixi 3 (8)

**Projektbericht** | Fabian Saad | Oktober-Dezember 2026

---

## Inhalt

1. [Kurzfassung](#1-kurzfassung)
2. [Ausgangslage und Ziel](#2-ausgangslage-und-ziel)
3. [Grundidee und Architektur](#3-grundidee-und-architektur)
4. [Chronologischer Ablauf](#4-chronologischer-ablauf)
   - 4.1 [Cross-Compiler und erstes init](#41-cross-compiler-und-erstes-init)
   - 4.2 [Zugang über USB: mtkclient, Treiber und BROM](#42-zugang-über-usb-mtkclient-treiber-und-brom)
   - 4.3 [Fastboot, TWRP und Backup](#43-fastboot-twrp-und-backup)
   - 4.4 [Vom boot.img zum eigenen System](#44-vom-bootimg-zum-eigenen-system)
   - 4.5 [Der PDF-Reader (bis v0.9)](#45-der-pdf-reader-bis-v09)
   - 4.6 [Gerätefunktionen (v0.10-v0.27)](#46-gerätefunktionen-v010-v027)
   - 4.7 [Eigenes Boot-Logo (v0.28)](#47-eigenes-boot-logo-v028)
   - 4.8 [Weitere Formate und Texteditor (v1.1-v1.6)](#48-weitere-formate-und-texteditor-v11-v16)
   - 4.9 [Audio (v1.7)](#49-audio-v17)
   - 4.10 [Video (v1.9)](#410-video-v19)
   - 4.11 [Sprachmemos (v1.10)](#411-sprachmemos-v110)
   - 4.12 [Kamera (Zwischenstand)](#412-kamera-zwischenstand)
   - 4.13 [Screenshots und SD-Karte (v1.11-v1.12)](#413-screenshots-und-sd-karte-v111-v112)
5. [Endstand](#5-endstand)
6. [Erkenntnisse](#6-erkenntnisse)
7. [Offene Punkte](#7-offene-punkte)
8. [Einsatz von KI](#8-einsatz-von-ki)
9. [Anhang](#9-anhang)

---

## 1 Kurzfassung

<img src="images/tablet.jpg" width="250" align="right" hspace="20">

Ich habe auf einem alten Android-Tablet (Alcatel OneTouch Pixi 3 (8), Modell 8070, MediaTek MT8127) Android vollständig durch ein eigenes, minimales System ersetzt. Vom Original ist nur der Linux-Kernel (3.10.54) geblieben. Alles, was nach dem Kernel läuft, ist ein einziges, selbst geschriebenes, statisch gelinktes C-Programm, das als `/init` (PID 1) startet. In diesem System gibt es keine Shell, keine dynamischen Bibliotheken und keinen Android-Dienst.

Das Programm zeichnet direkt in den Framebuffer, liest den Touchscreen roh aus dem Input-Subsystem und kann:

- PDF, EPUB, TXT, CBZ und Bilder anzeigen (MuPDF), mit Bibliothek, Ordnern, Suche und Texteditor
- Audio abspielen (MP3, WAV, OGG, M4A/AAC, FLAC, Opus) über Lautsprecher und Kopfhörer, ohne ALSA, direkt über den MediaTek-Treiber `/dev/eac`, dessen Einschaltsequenzen ich aus dem Original-Audiotreiber von Android herausgelesen habe
- Videos abspielen (FFmpeg, reine Software-Dekodierung, synchron zur Ton-Uhr)
- Audios über das eingebaute Mikrofon aufnehmen
- microSD-Karten einbinden und sich am PC als USB-Massenspeicher melden
- im ausgeschalteten Zustand laden (eigene Ladeanzeige) und sauber ausschalten
- mit eigenem Boot-Logo starten
- Screenshots mit Power + Lauter aufnehmen

Bei der Kamera bin ich so weit gekommen, dass beide Sensoren (OV5670 hinten, OV2680 vorne) erkannt werden und die Bilder am Chip ankommen. Das Schreiben der Bilder in den Arbeitsspeicher ist offen (Abschnitt 4.12 und 7).

Der größte Teil der Arbeit war nicht das Programmieren des Readers, sondern der Weg dorthin: überhaupt Zugriff auf das Gerät zu bekommen, eine defekte eMMC zu erkennen, das Boot-Image-Format zu verstehen und Hardware anzusteuern, für die es keine Dokumentation gibt.

| | |
|---|---|
| Gerät | Alcatel OneTouch Pixi 3 (8) WiFi, Modell 8070, FCC-ID 2ACCJB025 |
| SoC / PMIC | MediaTek MT8127 (ARMv7, 4 Kerne) / MT6323 (enthält auch den Audio-Codec) |
| RAM / Flash | 1 GB / 16 GB eMMC (14,4 GiB nutzbar, teilweise verschlissen) |
| Display / Touch | 800 x 1280, 32 bpp, Framebuffer `/dev/graphics/fb0` / Goodix GT9xx (`mtk-tpd`) |
| Kernel | Original-Kernel 3.10.54 aus der Stock-Firmware (unverändert) |
| Bootloader | lk ("KR080", Fastboot 0.5), entsperrt mit `fastboot oem unlock` |
| Recovery | TWRP 3.0.2.0 (no-touch): dient als Werkstatt mit Root-ADB |
| Eigenes System | `boot`-Partition: Original-Kernel + eigene Ramdisk mit einem einzigen Programm (`/init`) |
| Bibliotheken | MuPDF 1.24.10, FFmpeg 7.1, minimp3, dr_wav, stb_vorbis (alle statisch gelinkt) |
| Entwicklungs-PC | Windows 11 mit WSL (Ubuntu), Cross-Compiler `arm-linux-gnueabihf-gcc` |

---

## 2 Ausgangslage und Ziel

Das Tablet lag lange (jahrelang) ungenutzt herum und blieb beim Starten hängen, und selbst ein Zurücksetzen auf Werkseinstellungen half nicht. Wie sich später herausstellte, ist der Flash-Speicher (eMMC) in Teilen verschlissen und liefert dort falsche Daten, auch in der Systempartition (4.3.5).

Mein Ziel war, daran zu lernen, wie ein Linux-System wirklich startet und erste wirkliche Erfahrungen mit Hardware zu bekommen. Es sollte zu einem E-Reader werden, der nach dem Einschalten sofort ein Buch zeigt. Da das Tablet ohnehin nicht funktionierte, durfte es im schlimmsten Fall kaputtgehen.

---

## 3 Grundidee und Architektur

Ein MediaTek-Gerät startet in mehreren Stufen, jede lädt die nächste:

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

Meine Idee war, die Stufen 1 bis 4 unverändert zu lassen und nur Stufe 5 zu ersetzen. Der Original-Kernel enthält alle Treiber für genau dieses Gerät (Display, Touch, eMMC, Akku, Audio, Kamera). Die Ramdisk dagegen ist nur ein gepacktes Verzeichnis (cpio + gzip), das der Kernel beim Start entpackt. Liegt dort statt Androids `init` mein eigenes Programm, startet der Kernel eben mein Programm als PID 1.

Daraus ergibt sich der Aufbau:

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

## 4 Chronologischer Ablauf

Die Abschnitte folgen der Reihenfolge, in der ich gearbeitet habe, und sind nach Themen gegliedert. Die ersten Versionen von `init` hatten noch keine Versionsnummer. Ab v0.3 steht bei den Abschnitten die Version, in der eine Funktion dazukam.

### 4.1 Cross-Compiler und erstes `init`

Gebaut wird unter WSL (Ubuntu) für ARM. Das Programm wird statisch gelinkt, weil es auf der Ramdisk weder eine libc noch einen dynamischen Linker gibt.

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

Gebaut wird im Linux-Dateisystem von WSL und nicht auf dem Windows-Laufwerk (`/mnt/c`), weil dort Dateirechte nicht zuverlässig gespeichert werden. Die erste Version von `init.c` war winzig und sollte nur beweisen, dass eigener Code läuft:

- `/proc`, `/sys`, `/dev` einhängen. Falls der Kernel kein `devtmpfs` hat, ein `tmpfs` nehmen und die Gerätedateien mit `mknod` selbst anlegen (`/dev/kmsg` 1:11, `/dev/graphics/fb0` 29:0, `/dev/input/eventN` 13:64+N). Diese Vorsicht hat sich später als nötig herausgestellt: Der Stock-Kernel hat tatsächlich kein `devtmpfs`.
- Hintergrundbeleuchtung einschalten: `255` nach `/sys/class/leds/lcd-backlight/brightness` schreiben.
- Framebuffer öffnen, per `mmap` einblenden, blau füllen, mit `FBIOPAN_DISPLAY` anzeigen.
- Alle `/dev/input/event*` durchgehen, mit `EVIOCGABS` das Gerät mit `ABS_MT_POSITION_X/Y` suchen (Touchscreen) und an jeder Berührung ein weißes Quadrat malen.
- Statusmeldungen über Farben (z.B. roter Streifen = kein Touch-Gerät gefunden) und über `/dev/kmsg` ins Kernel-Log, weil es keine Konsole gibt.

### 4.2 Zugang über USB: mtkclient, Treiber und BROM

#### 4.2.1 Android startet nicht mehr

Der Plan war, über ADB Informationen zu sammeln und die Partitionen zu sichern. Android blieb jedoch immer beim Start hängen, und auch nach über zwei Stunden und einem zusätzlichen *wipe cache partition* wurde daraus nichts. Recovery und Bootloader funktionierten noch, Android nicht. Damit gab es kein ADB. (Die eigentliche Ursache habe ich später gefunden: Der Flash-Speicher ist in Teilen der Systempartition verschlissen, siehe 4.3.5.)

#### 4.2.2 MediaTek-Flashmodus mit mtkclient

MediaTek-Chips haben unterhalb des Betriebssystems zwei Service-Zugänge über USB: **BROM** (USB-ID `0E8D:0003`) und **Preloader** (`0E8D:2000`). Beide sind nach dem Anstecken nur für einen kurzen Moment ansprechbar. Das Open-Source-Werkzeug [mtkclient](https://github.com/bkerler/mtkclient) kann darüber den Flash lesen und schreiben.

```powershell
python mtk.py rf C:\pixi-backup\full_dump.bin
```

Ergebnis: `Waiting for PreLoader VCOM`, und nach dem Anstecken in Dauerschleife:

```
Preloader - [LIB]: Status: Handshake failed, retrying...
```

Egal mit welcher Tastenkombination.

#### 4.2.3 Fehlender Treiber

Meine erste Vermutung war ein fehlender Treiber. Ich habe *MediaTek PreLoader USB VCOM (Android)* aus dem Microsoft-Update-Katalog genommen. Die Installation brach zuerst mit "Datei nicht gefunden" ab: Laut `cdc-acm.inf` liegt der Treiber in einem Unterordner `x64`, der Explorer entpackt `.cab`-Dateien aber ohne Ordner. Mit `cabextract` entpackt, ließ er sich installieren:

```powershell
pnputil /add-driver C:\mtk-driver\cdc-acm.inf /install
```

Um zu sehen, was Windows überhaupt vom Tablet sieht:

```powershell
Get-PnpDevice | Where-Object InstanceId -like "*VID_0E8D*" | Format-Table Status, Class, FriendlyName, InstanceId -AutoSize
```

Es zeigte zwei Dinge: ein "MT65xx Preloader" (`PID_2000`) ohne Treiberklasse und ein "Serielles USB-Gerät (COM3)" mit `PID_0003` (das Tablet war also irgendwann unbemerkt im BROM-Modus gewesen und Windows hatte dafür seinen eigenen Seriell-Treiber geladen).

Alte Einträge habe ich so aufgeräumt:

```powershell
pnputil /remove-device "USB\VID_0E8D&PID_2000\6&3365FBAF&0&8"
pnputil /enum-drivers /class Ports      # shows: oem97.inf = cdc-acm.inf (MediaTek)
```

#### 4.2.4 Speicherintegrität

Der MediaTek-Treiber `usb2ser.sys` wird von der Windows-11-Speicherintegrität (Kernisolierung) blockiert. Da ich die Speicherintegrität nicht ausschalten wollte, flog der Treiber wieder raus:

```powershell
pnputil /remove-device "<InstanceId>"
pnputil /delete-driver oem97.inf /uninstall
```

Ohne den Treiber meldete mtkclient `USB enumeration error: Operation not supported or unimplemented on this platform`. mtkclient spricht unter Windows über libusb und braucht dafür den Filtertreiber UsbDk:

```powershell
Invoke-WebRequest -Uri "https://github.com/daynix/UsbDk/releases/download/v1.00-22/UsbDk_1.0.22_x64.msi" -OutFile "UsbDk_1.0.22_x64.msi"
msiexec /i UsbDk_1.0.22_x64.msi
Get-Service UsbDk
```

Danach blieb es im Preloader-Modus bei "Handshake failed", und mit gedrückten Tasten kam wieder der Enumeration-Fehler. Die Erklärung dafür: Im BROM-Modus hängt der Windows-eigene Seriell-Treiber am Gerät, mtkclient muss dann über den COM-Port sprechen (`--serialport`, gefunden mit `python mtk.py rs -h`).

#### 4.2.5 BROM-Handshake klappt

Für den zweiten Anlauf hatte ich drei Pläne: a) Windows über COM3, b) eine Linux-VM mit durchgereichtem USB-Gerät, c) ein Ubuntu-Live-Stick. Außerdem habe ich ein anderes USB-Kabel genommen.

Diesmal habe ich mtkclient mit `--serialport COM3` gestartet und das ausgeschaltete Tablet mit gedrückter Lauter-Taste angesteckt:

```powershell
python mtk.py rs 0 262144 --serialport COM3
```

```
Handshake successful (BROM mode)
CPU: MT8127/MT3367/AC8227L()    HW code: 0x8127
SBC enabled: False   SLA enabled: False   DAA enabled: False
DaHandler - Device is unprotected.
```

Zwei wichtige Informationen: Der Chip ist ein MT8127 (ich war bis dahin von einem MT8312 ausgegangen), und das Gerät ist ungeschützt, also kein Secure Boot (SBC) und keine Authentifizierung des Download-Agents (SLA/DAA).

Trotzdem kam kein Dump zustande. Die Ausgabe ging weiter und blieb hier hängen:

```
DALegacy - DRAM config needed for : <CID>
Detected preloader: ...preloader_br6580_weg_l.bin
DALegacy - RAM-Length: 0x0
```

Im BROM-Modus ist der Preloader noch nicht gelaufen, der RAM ist also nicht initialisiert. Der Download-Agent von mtkclient braucht dafür die RAM-Timings aus dem Preloader dieses Geräts. mtkclient hatte in seiner Sammlung keinen für den MT8127 und nahm einen falschen (für einen MT6580). Den richtigen Preloader bekommt man nur aus dem Gerät selbst.

Ich fand aber einen XDA-Thread zu genau diesem Modell ("Alcatel OneTouch Pixi 3 (8) WiFi Model 8070 mt8127 Custom Recovery TWRP 3.0.2.0"), der den MT8127 bestätigt und ein TWRP-Image anbietet.

#### 4.2.6 Sackgasse: Linux-VM

Plan b war eine Kali-VM in VirtualBox mit USB-Filter für das Tablet:

```powershell
$vb = "C:\Program Files\Oracle\VirtualBox\VBoxManage.exe"
$vm = "<VM name>"
& $vb list extpacks
& $vb extpack install --replace Oracle_VirtualBox_Extension_Pack-7.2.14.vbox-extpack
& $vb modifyvm $vm --usbohci on --usbehci on
& $vb usbfilter add 0 --target $vm --name "MTK Preloader" --vendorid 0e8d --productid 2000
& $vb usbfilter add 1 --target $vm --name "MTK BROM"      --vendorid 0e8d --productid 0003
```

In der VM:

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

Das Ergebnis war "Handshake failed" und `dmesg` zeigte beim Anstecken gar nichts. Das Gerät kam in der VM nie an. Vermutlich ist das Zeitfenster von BROM und Preloader zu kurz für die USB-Durchreichung. Die VM war damit raus.

### 4.3 Fastboot, TWRP und Backup

#### 4.3.1 Fastboot

Lauter + Power beim Einschalten öffnet ein Boot-Auswahlmenü (Recovery / Fastboot / Normal).

Im Fastboot-Modus zeigte `fastboot devices` zuerst nichts. Also wieder nachsehen, was Windows sieht:

```powershell
Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -match "VID_18D1|VID_0BB4|VID_0E8D" -or $_.Status -ne "OK" }
```

Ein Gerät "Android" mit `USB\VID_0BB4&PID_0C01\<SERIAL>`, Status "Error", wurde gefunden. Es fehlte nur der Treiber. Hier passt der offizielle Google-USB-Treiber:

```powershell
Invoke-WebRequest "https://dl.google.com/android/repository/usb_driver_r13-windows.zip" -OutFile usb_driver.zip
Expand-Archive usb_driver.zip -DestinationPath C:\
```

```powershell
cd C:\platform-tools
.\fastboot devices
.\fastboot getvar all
```

`getvar all` lieferte unter anderem `product: KR080`, `kernel: lk`, `unlocked: no`, `secure: yes`, `max-download-size: 134217728` und die komplette Partitionsliste mit Größen (Anhang A).

#### 4.3.2 Bootloader entsperren

Mit gesperrtem Bootloader lässt sich nichts flashen:

```powershell
.\fastboot oem unlock        # (bootloader) Start unlock flow ... OKAY [68.433s]
.\fastboot getvar unlocked   # unlocked: yes
```

Das Entsperren löscht `userdata`. Welche Folgen das noch hatte, zeigte sich erst später (siehe 4.4.3).

#### 4.3.3 TWRP

Aus dem XDA-Thread stammt `alcatel-pixi-3-8-twrp-3.0.2.0-no-touch-recovery-v2.2.img` (6,9 MB, vorher auf Viren geprüft). Der Touchscreen funktioniert darin nicht, bedient wird es über ADB.

Ich wollte TWRP zuerst nur in den RAM laden, ohne etwas zu überschreiben:

```powershell
.\fastboot boot alcatel-pixi-3-8-twrp-3.0.2.0-no-touch-recovery-v2.2.img
# Sending 'boot.img' (7098 KB) OKAY
# Booting FAILED (remote: 'unknown command')
```

Der Bootloader (lk) dieses Geräts kennt den Befehl `boot` nicht. Es blieb nur, TWRP fest auf die Recovery-Partition zu schreiben. Das überschreibt das Original-Recovery ohne Backup, lässt aber `boot` (und somit den Original-Kernel) gleich. Das Risiko habe ich bewusst genommen:

```powershell
.\fastboot flash recovery alcatel-pixi-3-8-twrp-3.0.2.0-no-touch-recovery-v2.2.img
# Sending 'recovery' (7098 KB) OKAY / Writing 'recovery' OKAY [0.385s]
```

Ich hatte auch das Problem, dass mit eingestecktem USB-Kabel das Tablet in einer Endlosschleife neustartet, auch TWRP. Also musste ich immer ohne Kabel booten und das Kabel erst anstecken, wenn TWRP läuft.

```powershell
.\adb wait-for-device
.\adb devices          # <SERIAL>  device
.\adb shell id         # uid=0(root) gid=0(root)
```

Damit hatte ich zum ersten Mal eine Root-Shell auf dem Gerät.

#### 4.3.4 Partitionslayout und Backup

```powershell
.\adb shell cat /proc/dumchar_info
.\adb shell ls -l /dev/block/
.\adb shell cat /proc/partitions
```

Erkenntnisse: Die eMMC hat 15 133 696 KB, also 16 GB. Der Preloader liegt im separaten Boot-Bereich `mmcblk0boot0`. Die Partitionen (nvram, seccfg, uboot, boot, recovery, logo usw.) haben keine eigene Gerätedatei, sondern liegen an festen Offsets in `mmcblk0`. Eigene Gerätedateien haben nur `p2` protect_f, `p3` protect_s, `p4` sec_ro, `p5` custom, `p6` system, `p7` cache und `p8` userdata.

Backup Teil 1. Boot-Bereiche und alles vor der Partition `custom` (die ersten 0x6780000 Bytes):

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

Alle drei Prüfsummen stimmten überein (Werte in Anhang B). `boot0.bin` ist der Preloader, den mtkclient im BROM-Modus gebraucht hätte. Das Henne-Ei-Problem aus 4.2.5 war damit gelöst.

Backup Teil 2. Die großen Partitionen direkt per `adb pull`:

```powershell
& $adb pull /dev/block/mmcblk0p2 protect_f.img
& $adb pull /dev/block/mmcblk0p3 protect_s.img
& $adb pull /dev/block/mmcblk0p4 sec_ro.img
& $adb pull /dev/block/mmcblk0p5 custom.img      # 1.6 GB
& $adb pull /dev/block/mmcblk0p6 android.img     # 700 MB
```

#### 4.3.5 eMMC liefert falsche Daten

Beim Vergleich der Prüfsummen stimmten die kleinen Partitionen überein, die großen (`custom` und `system`) aber nicht. Die MD5-Summe auf dem Tablet war eine andere als die der kopierten Datei.

Um die Ursache einzugrenzen, bin ich die möglichen Erklärungen der Reihe nach durchgegangen. Zuerst habe ich mit `adb shell mount` geprüft, ob die Partition vielleicht eingehängt ist und sich während des Kopierens ändert. Eingehängt war aber nur `cache`. Als Nächstes kam die USB-Übertragung in Verdacht. Ich habe deshalb `md5sum /dev/block/mmcblk0p6` zweimal direkt auf dem Tablet ausgeführt, ganz ohne USB, und trotzdem zwei verschiedene Prüfsummen bekommen. Der Fehler entsteht also schon beim Lesen auf dem Gerät. Der Kernel meldete dabei allerdings keinen einzigen Lesefehler: `dmesg | grep -v binder | grep -iE 'mmc|msdc|crc|timeout|i/o error'` blieb leer. Blieb noch der Arbeitsspeicher. Dafür habe ich 200 MB Zufallsdaten nach `/tmp` geschrieben, das auf dem Tablet im RAM liegt, und dreimal die Prüfsumme gebildet. Sie war jedes Mal gleich, der RAM ist also in Ordnung:

```powershell
& $adb shell "dd if=/dev/urandom of=/tmp/ramtest bs=1048576 count=200"
& $adb shell "md5sum /tmp/ramtest"     # 3x: e4301e2aa5451a1902b2f0492f117603
```

Die eMMC liefert also beim Lesen sporadisch falsche Daten, ohne einen Fehler zu melden. Um trotzdem ein möglichst gutes Backup zu bekommen, habe ich jede der beiden Partitionen dreimal ausgelesen und ein kleines Python-Skript genutzt (`majority.py`), das die Kopien blockweise (4096 Bytes) vergleicht und pro Block die Mehrheit nimmt. Gibt es keine Blockmehrheit, wird byteweise abgestimmt. Offsets ohne Mehrheit landen in einer `.bad.txt`. Das Skript habe ich vorher mit absichtlich beschädigten Testdateien geprüft.

```powershell
& $adb pull /dev/block/mmcblk0p6 android2.img
& $adb pull /dev/block/mmcblk0p6 android3.img
& $adb pull /dev/block/mmcblk0p5 custom2.img
& $adb pull /dev/block/mmcblk0p5 custom3.img
python majority.py android_final.img android.img android2.img android3.img
python majority.py custom_final.img  custom.img  custom2.img  custom3.img
```

Das Ergebnis:

- `system`: 202 von 179 200 Blöcken auffällig und alle in einem zusammenhängenden Bereich (0x4F52000 bis 0x53DB000, rund 4,5 MB).
- `custom`: 802 von 409 600 Blöcken auffällig, 774 davon ohne jede Mehrheit.
- In den auffälligen Blöcken sind alle drei Kopien verschieden. Im ersten defekten Block unterscheiden sich 643 von 4096 Bytes. Das ist also Rauschen, kein einzelnes gekipptes Bit.

Das sind also keine zufälligen Übertragungsfehler, sondern physisch verschlissene Bereiche im Flash. Damit war auch erklärt, warum Android nicht mehr startete: Ein Teil der Systempartition ist nicht mehr lesbar.

Konsequenzen für das Projekt:

- Mein System liegt in `boot` (im vorderen Bereich, der sich mehrfach identisch lesen ließ) und wird beim Start komplett in den RAM geladen.
- Alles, was ich aus der eMMC lese und später wieder schreiben will, lese ich mehrfach und vergleiche die Prüfsummen.
- Bücher und Medien gehören auf eine microSD-Karte.

### 4.4 Vom boot.img zum eigenen System

#### 4.4.1 Boot-Image zerlegen

Die `boot`-Partition hat keine eigene Gerätedatei, sie steckt im Backup `user_head.bin` an Offset 0x3D80000 (16 MB groß, Werte aus `/proc/dumchar_info`):

```bash
mkdir -p stock && cd stock
dd if=/mnt/c/pixi-backup/twrp/user_head.bin of=boot.img bs=131072 skip=$((0x3D80000/131072)) count=$((0x1000000/131072))
head -c 8 boot.img          # ANDROID!

sudo apt install -y abootimg
abootimg -i boot.img
abootimg -x boot.img        # bootimg.cfg, zImage, initrd.img
```

`abootimg -i` zeigt ein normales Android-Boot-Image: Seitengröße 2048, Kernel 3 694 752 Bytes an Adresse 0x80008000, Ramdisk 791 281 Bytes an 0x84000000, Tags an 0x80000100, leere Kernel-Kommandozeile.

Beim Blick in die extrahierten Dateien fiel aber auf, dass weder der Kernel noch die Ramdisk mit ihren üblichen Signaturen beginnen:

```bash
xxd -l 64 zImage
# 88 16 88 58  a0 5e 38 00  4b 45 52 4e 45 4c 00 ... ("KERNEL") ... ff ff ff
xxd -l 64 initrd.img
# 88 16 88 58  f1 10 0c 00  52 4f 4f 54 46 53 00 ... ("ROOTFS") ... ff ff ff
```

MediaTek setzt vor Kernel und Ramdisk jeweils einen eigenen 512-Byte-Kopf: Magic `0x58881688` (Little Endian), dann die Größe der Nutzdaten (0x385EA0 = 3.694.240 = Dateigröße minus 512), dann ein Name mit 32 Bytes, der Rest ist mit `0xFF` aufgefüllt. Ohne diesen Kopf würde der Bootloader meine Ramdisk nicht akzeptieren.

Dafür habe ich ein kleines Skript `mtkhdr.py` (Anhang C) benutzt und es am Original geprüft, durch Kopf abschneiden, neu erzeugen und vergleichen.

```bash
tail -c +513 stock/initrd.img > /tmp/initrd_raw
python3 mtkhdr.py ROOTFS /tmp/initrd_raw /tmp/initrd_test.img
cmp stock/initrd.img /tmp/initrd_test.img       # no output = bit-for-bit identical
```

Die Original-Ramdisk habe ich zum Nachschlagen entpackt (das war später der Schlüssel zum Touch-Problem):

```bash
mkdir -p ramdisk
tail -c +513 stock/initrd.img | gunzip | (cd ramdisk && cpio -id)
# init, init.rc, init.mt8127.rc, fstab.mt8127, ...
```

#### 4.4.2 Erstes eigenes Image

```bash
cd rootfs && find . | cpio -o -H newc --owner=0:0 | gzip > ../ramdisk.cpio.gz && cd ..
python3 mtkhdr.py ROOTFS ramdisk.cpio.gz ramdisk_mtk.img
abootimg --create pixi-boot.img -f stock/bootimg.cfg -k stock/zImage -r ramdisk_mtk.img
abootimg -i pixi-boot.img
cp pixi-boot.img /mnt/c/platform-tools/
```

Kernel und Konfiguration (`bootimg.cfg`) stammen unverändert aus dem Original, nur die Ramdisk ist neu. Zur Sicherheit habe ich das Image zuerst auf die Recovery-Partition geschrieben und nicht auf `boot`:

```powershell
.\fastboot flash recovery pixi-boot.img
```

Ich startete über das Boot-Menü Recovery und das Alcatel-Logo ging im 3-Sekunden-Takt in einer Endlosschleife an und aus.

#### 4.4.3 Die Recovery-Schleife: Der Fehler lag nicht in meinem Image

Ohne Bildschirmausgabe und ohne Konsole brauchte ich eine andere Informationsquelle. Der MediaTek-Kernel hebt das Log des vorherigen Starts im RAM auf: `/proc/last_kmsg`. Dafür musste TWRP zurück auf die Recovery-Partition. TWRP startete aber auch ständig neu, also habe ich das kurze Zeitfenster mit einer Schleife abgewartet:

```powershell
while ($true) {
  .\adb wait-for-device
  .\adb pull /proc/last_kmsg last_kmsg.txt
  if (Test-Path last_kmsg.txt) { "DONE"; break }
}
```

Das Log (6521 Bytes) zeigte, dass das gar nicht mein Image war, sondern Android:

```
EXT4-fs (mmcblk0p8): VFS: Can't find ext4 filesystem
fs_mgr: /emmc@usrdata is wiped ... Suggest recovery
init: fs_mgr_mount_all suggested recovery, so wiping data via recovery.
Restarting system with command 'recovery'.
```

`fastboot oem unlock` hatte nämlich `userdata` ohne Dateisystem hinterlassen. Android bemerkt das beim Start, hinterlegt in der Partition `misc` den Auftrag "Daten löschen" und startet ins Recovery. Das Original-Recovery, das diesen Auftrag ausführen könnte, gab es ja nicht mehr. Also: Recovery startet neu, dann Android, das wieder den Auftrag hinterlegt und ins Recovery startet, und so weiter.

Also löschte ich den Auftrag in `misc` und legte die Dateisysteme an. `fastboot erase misc` kennt dieser Bootloader nicht (`FAILED (remote: 'unknown command')`), deshalb habe ich die Partition mit Nullen überschrieben:

```powershell
[IO.File]::WriteAllBytes("C:\platform-tools\zero_misc.img", (New-Object byte[] 524288))
.\fastboot flash misc zero_misc.img
.\fastboot format:ext4 cache
.\fastboot format:ext4 userdata
```

Danach lief TWRP stabil.

#### 4.4.4 `init` in TWRP testen

Um nicht für jeden Versuch flashen zu müssen, bekam `init.c` zwei Betriebsarten: Läuft es als PID 1, richtet es das System ein. Wird es als normales Programm gestartet (`getpid() != 1`), überspringt es das und schreibt seine Meldungen auf die Konsole. So kann ich es in TWRP über ADB ausführen:

```bash
arm-linux-gnueabihf-gcc -static -O2 -Wall -o init init.c
cp init /mnt/c/platform-tools/pixi-init
```
```powershell
.\adb push pixi-init /tmp/pixi-init
.\adb shell chmod 755 /tmp/pixi-init
.\adb shell /tmp/pixi-init
```

Die Ausgabe (gekürzt):

```
fb 800x1280 (virt 800x2560), 32 bpp, stride 3200, R16/8 G8/8 B0/8, yoffset 1280
event0: mtk-kpd   event1: ACCDET   event2: hwmdata
Touch on /dev/input/event3 (mtk-tpd), X 0..800, Y 0..1280
```

Der Bildschirm wurde blau. Mein erster eigener Code auf dem Display funktionierte. Das Pixelformat ist BGRA mit 3200 Bytes pro Zeile. Nur Touch-Ereignisse kamen keine.

Die Prüfung dazu: `cat /dev/input/event3 | od -x` lieferte nichts, und der Interrupt-Zähler in `/proc/interrupts` stieg nicht. Die Erklärung fand ich beim Vergleich der Kernel:

```bash
abootimg -x twrp.img
md5sum zImage ../stock/zImage      # 23e23c95...  vs.  c79d9aea...
```

TWRP bringt einen anderen Kernel mit als das Original und deshalb heißt es "no touch". Ein Touch-Test in TWRP sagt also nichts über mein System aus.

#### 4.4.5 Eigenes System bootet

Ein weiterer Versuch über die Recovery-Partition hatte wieder unregelmäßige Neustarts zur Folge, weil Android auf `boot` immer wieder dazwischenfunkte. Also habe ich Android ganz aus dem Spiel genommen: TWRP bleibt auf `recovery`, mein Image kommt auf `boot`. Das originale `boot.img` habe ich vorher bereitgelegt.

```powershell
.\fastboot flash recovery alcatel-pixi-3-8-twrp-3.0.2.0-no-touch-recovery-v2.2.img
.\fastboot flash boot pixi-boot.img
```

Ab hier ist das Tablet kein Android-Gerät mehr.

#### 4.4.6 Touchscreen funktioniert nicht

Der Bildschirm war blau ohne roten Streifen: Das Touch-Gerät wurde gefunden, aber es reagierte nicht. Das Problem war, dass es keine Konsole gab und `/proc/last_kmsg` nach einem harten Ausschalten per Taste nicht existierte. Also hängte ich in `init` die `cache`-Partition ein (Gerätedatei mit `mknod` 179:7 anlegen, ext4) und ließ es nach 10 und 20 Sekunden eine Datei `/cache/pixi-diag.txt` schreiben, mit dem Kernel-Log (`klogctl`, entspricht `dmesg`), `/proc/interrupts`, `/proc/bus/input/devices` und `/proc/mounts`. Ein grüner Balken zeigte, dass gespeichert wurde, ein gelber, dass sich `cache` nicht einhängen ließ. Ausgelesen wird in TWRP:

```powershell
.\adb pull /cache/pixi-diag.txt
.\adb shell "rm /cache/pixi-diag.txt"
```

Das Log zeigte, dass der Treiber sauber lädt:

```
mtk-tpd: enter tpd_probe
<<-GTP-INFO->> create proc entry gt9xx_config success
tpd_probe, tpd_driver_name=gt9xx
input: mtk-tpd as /devices/virtual/input/input3
```

Der Touch-Controller ist also ein Goodix GT9xx an I2C, der Interrupt-Zähler blieb aber bei 2 stehen. Ein Versuch, das Gerät per `echo on > /sys/power/state` aufzuwecken, ging nicht.

Meine Überlegung war: Unter Android funktioniert der Touchscreen mit genau diesem Kernel. Was macht Androids `init` anders als meins? Ich suchte in den Init-Skripten der Original-Ramdisk:

```bash
grep -rn -iE "tpd|gt9|touch|ctp|tp_" ramdisk/*.rc
# init.mt8127.rc:227:    write /sys/class/misc/tp_cfg/cfg_load_enable 1
```

Androids `init` schreibt beim Start eine `1` in eine sysfs-Datei, die dem Goodix-Treiber erlaubt, seine Konfiguration in den Controller zu laden. Das habe ich in `init.c` nachgebaut, aber immer noch kein Touch.

Die neue Diagnose-Datei zeigte, wo der Treiber jetzt hing: in einer Warteschleife mit den Meldungen `Request main clock` und `Waiting for FS / /data not mounted`. Der Treiber möchte eine Takt-Kalibrierung unter `/data` ablegen und wartet, bis `/data` eingehängt ist. Also ließ ich `init` die Partition `userdata` nach `/data` einhängen (`mknod` 179:8, ext4), bevor es `cfg_load_enable` schreibt. Danach funktionierte der Touchscreen.

Es waren also zwei Bedingungen, die bei Android nebenbei erfüllt sind und die nirgends dokumentiert sind. Gefunden habe ich beide nur über das Kernel-Log und die Original-Ramdisk.

#### 4.4.7 Flüssig zeichnen, Build-Fallen, `build.sh`

**Flüssig zeichnen**: Anfangs gab es pro Touch-Ereignis (rund 100 pro Sekunde) ein `FBIOPAN_DISPLAY`, das auf den Bildwechsel wartet, plus eine Zeile ins Kernel-Log, die der MTK-Kernel blockierend auf die serielle Schnittstelle ausgibt. Lösung: Alle wartenden Ereignisse auf einmal einlesen, einmal pro Durchgang anzeigen, nichts pro Ereignis loggen.

**Build-Fehler** `'struct input_event' has no member named 'time'`: Auf Ubuntu ist `time_t` für armhf 64 Bit breit, die Felder heißen dort `input_event_sec` und `input_event_usec`.

**build.sh** Ich hatte die Build-Befehle einzeln hintereinander eingegeben. Nach dem Compile-Fehler liefen die restlichen Schritte trotzdem durch, und im Image landete das **alte** `init`. Seitdem gibt es `build.sh` mit `set -euo pipefail`, das bei jedem Fehler sofort abbricht (Anhang C).

```bash
sed -i 's/\r$//' build.sh && chmod +x build.sh
./build.sh           # build only
./build.sh flash     # build and flash to boot via fastboot.exe (called from WSL)
```

### 4.5 Der PDF-Reader (bis v0.9)

#### 4.5.1 MuPDF für ARM bauen

Zum Anzeigen von PDFs nehme ich MuPDF als Bibliothek, denn fertige Framebuffer-Viewer wie fbpdf sind für Tastatur und Terminal gebaut.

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

Zwei Stolperfallen:
1. `HAVE_OBJCOPY=no`: Sonst bettet MuPDF seine Schriften mit den Werkzeugen des Build-Rechners ein und erzeugt x86-Objekte, die sich nicht in ein ARM-Programm linken lassen. Mit `no` werden die Schriften als C-Quelltext eingebaut.
2. `$'\r': command not found` in `scripts/hexdump.sh`: In WSL war `core.autocrlf=true` gesetzt (von Git für Windows übernommen). Git hatte die Skripte mit Windows-Zeilenenden ausgecheckt.

```bash
git config --global core.autocrlf false
git rm --cached -r -q . && git reset --hard -q
file scripts/hexdump.sh            # must not report "with CRLF line terminators"
rm -rf build/arm generated         # and rebuild
```

Ergebnis: `build/arm/libmupdf.a` (5,1 MB) und `libmupdf-third.a` (5,7 MB).

#### 4.5.2 Erster Reader

Kurz darauf lief die erste Version: erstes PDF in `/data` suchen, Seite mit MuPDF auf Bildschirmbreite rendern, zeilenweise in den Framebuffer kopieren, Tippen rechts/links blättert, die letzte Seite wird gespeichert.

PDFs kamen anfangs über TWRP auf das Gerät:

```powershell
.\adb shell "mount /data"
.\adb push "C:\...\book.pdf" /data/
.\adb shell "ls -l /data/*.pdf"
```

Danach ins Fastboot-Menü und `./build.sh flash` und das Tablet zeigte nach dem Einschalten ein Buch.

#### 4.5.3 Ausbau zum Reader (v0.3-v0.9)

Aus dem Ein-Buch-Reader wurde über viele kleine Versionen ein vollständiger Reader: zuerst ein Menü mit Seitenregler, Helligkeit und Akkuanzeige (noch ohne Versionsnummer), dann Deutsch/Englisch und der Lesestand pro Buch (v0.3), Seitenzahl-Eingabe und Querformat (v0.4/v0.5) sowie Zoom via Doppeltippen und mit zwei Fingern (v0.6-v0.9). Erwähnenswert sind noch:

- Das Display ist physisch immer 800 x 1280. Für das Querformat rechne ich mit einer Transformationsmatrix (`fz_make_matrix(0, 1, -1, 0, W, 0)`).
- Lesestände stehen in `/data/pixi-pages.txt` ("Seite Pfad" pro Zeile). Geschrieben wird in eine `.tmp`-Datei, dann `fsync` und `rename`. So bleibt bei einem Stromausfall immer eine gültige Datei übrig.
- Jedes Flashen kostet Zeit (Fastboot-Menü, flashen, Kabel ab, booten). Deshalb hat `init` einen Testmodus: Mit Umgebungsvariablen schreibt es statt in den Framebuffer in eine Datei und lässt sich unter QEMU am PC ausführen:

```bash
PIXI_FAKEFB=screen.raw PIXI_BOOKS=books qemu-arm-static ./init
# or do: PIXI_FAKEFB=screen.raw PIXI_OPEN="books/Schuld und Sühne.pdf" PIXI_MENU=1 qemu-arm-static ./init
python3 -c "from PIL import Image; Image.frombytes('RGBA', (800, 1280), open('screen.raw', 'rb').read(), 'raw', 'BGRA').save('screen.png')"
```

<p align="center">
  <img src="images/reader-menu.png" width="250"><br>
  <i>Buch mit geöffnetem Menü</i>
</p>

### 4.6 Gerätefunktionen (v0.10-v0.27)

Ab v0.10 startet das Tablet in eine Bibliothek mit Ordnern und Vorschaubildern statt direkt in ein Buch, ab v0.19 lassen sich Ordner und Bücher über eine eigene Bildschirmtastatur verwalten, ab v0.23 gibt es eine Suche.

<p align="center">
  <img src="images/library.png" width="250">
  <img src="images/settings.png" width="250">
  <img src="images/library-select.png" width="250"><br>
  <i>Bibliothek, Schnelleinstellungen, Auswahl von Dateien</i>
</p>

#### 4.6.1 Laden im ausgeschalteten Zustand (v0.10)

Steckte ich das ausgeschaltete Tablet ans Ladegerät, erschien das Alcatel-Logo und dann der Reader statt einer Ladeanzeige. Der Bootloader startet beim Anstecken des Ladegeräts ganz normal die `boot`-Partition und teilt dem Kernel nur den Boot-Modus mit. Die Ladeanimation war bei Android Aufgabe der Ramdisk, die ich ersetzt habe. Der Kernel stellt den Modus in sysfs bereit:

```
/sys/class/BOOT/BOOT/boot/boot_mode      0 = normal start, 8 = charging while powered off
```

Also muss `init` `boot_mode` als Erstes lesen. Bei `8` zeigt es nur eine große Akkuanzeige (aus `/sys/class/power_supply/battery/capacity` und `status`). Das Laden selbst regelt der Kernel.

#### 4.6.2 microSD-Karte (v0.11)

Wegen der verschlissenen eMMC gehören die Bücher auf eine microSD (FAT32, höchstens 32 GB, exFAT kann dieser Kernel nicht). Ohne Kartenleser habe ich die Karte zuerst über TWRP befüllt:

```powershell
.\adb shell mount | findstr mmcblk1
# /dev/block/mmcblk1p1 on /external_sd type vfat (... codepage=437,iocharset=iso8859-1 ...)
```

Mit `iocharset=iso8859-1` werden Umlaute in Dateinamen verstümmelt. Also mit UTF-8 neu einhängen:

```powershell
.\adb shell "umount /external_sd && mount -t vfat -o utf8,shortname=mixed /dev/block/mmcblk1p1 /external_sd"
.\adb push "C:\...\book.pdf" /external_sd/
.\adb shell sync
```

Im eigenen System gibt es wieder kein `devtmpfs`, also sucht `init` die Karte selbst: Es schaut in `/sys/block` nach `mmcblk1`, liest Major und Minor aus `/sys/block/mmcblk1/mmcblk1p1/dev`, legt die Gerätedatei mit `mknod` an und hängt sie als `vfat` mit `utf8` ein. Ob eine Karte eingesteckt oder entfernt wurde, merkt es durch regelmäßiges Nachsehen in `/sys/block`.

#### 4.6.3 USB-Option (v0.21)

Der Weg über TWRP war umständlich. Der Android-USB-Gadget-Treiber ist vorhanden und wird nur über sysfs gesteuert:

```
/sys/class/android_usb/android0/enable                  <- 0
/sys/class/android_usb/android0/functions               <- mass_storage
/sys/class/android_usb/android0/f_mass_storage/lun/file <- /dev/block/sdcard
/sys/class/android_usb/android0/enable                  <- 1
```

Genau diese Schreibzugriffe macht `init`, wenn ich im Menü "USB-Verbindung" antippe (vorher hängt es die SD-Karte aus, damit nicht zwei Systeme gleichzeitig darauf schreiben). Am PC erscheint die Karte als normales Laufwerk. Wirft der PC das Laufwerk aus, wird die `lun`-Datei leer, und `init` hängt die Karte wieder ein.

#### 4.6.4 Sauberes Ausschalten (v0.27)

Windows meldete beim USB-Zugriff "Laufwerk überprüfen und reparieren". Die Karte war nämlich nie sauber ausgehängt worden, denn ich hatte das Tablet immer per langem Tastendruck hart ausgeschaltet. Jetzt schaltet ein kurzer Druck auf Power den Bildschirm aus und an, ein langer zeigt "Ausschalten?". Beim Ausschalten macht `init`, was sonst ein Betriebssystem tut: `sync`, SD-Karte und `/data` aushängen und dann `reboot(RB_POWER_OFF)`.

---

### 4.7 Eigenes Boot-Logo (v0.28)

Das Alcatel-Logo beim Einschalten kommt vom Bootloader, noch vor dem Kernel, aus der Partition `logo`. Das ist der einzige Eingriff außerhalb von `boot`, und ein Fehler hier könnte den Start stören. Deshalb bin ich in vier Schritten vorgegangen.

1. Auslesen (dreimal, wegen der eMMC): Die Partition liegt laut `/proc/dumchar_info` an Offset 0x6400000 (= Sektor 204 800) und ist 3 MB (= 6144 Sektoren) groß:

```powershell
.\adb shell "dd if=/dev/block/mmcblk0 of=/tmp/logo1.bin bs=512 skip=204800 count=6144"
.\adb pull /tmp/logo1.bin C:\pixi-backup\logo\          # same for logo2.bin, logo3.bin
Get-FileHash C:\pixi-backup\logo\*.bin -Algorithm MD5
# all three: 6E2C0A45303B3FDB4BB6FEA473C0CFB2
```

2. Format entschlüsseln: Da war derselbe 512-Byte-MTK-Kopf wie im Boot-Image, diesmal mit dem Namen `LOGO`. Dahinter folgen eine Anzahl (39), eine Gesamtgröße und eine Tabelle mit 39 Offsets. An jedem Offset beginnt ein zlib-Datenstrom. Entpackt hat jedes Bild genau 800 x 1280 x 4 Bytes (rohe BGRA-Pixel). Bild 0, 1 und 38 sind das Logo, der Rest ist die Ladeanimation.

Dafür habe ich `logotool.py` geschrieben. Der wichtigste Test: Das Werkzeug muss die Original-Partition zerlegen und **bytegleich** wieder zusammensetzen können (`logotool.py rebuild`). Erst dann vertraue ich darauf, dass ich das Format verstanden habe. Das neue Logo ersetzt nur die drei Logo-Bilder, alles andere bleibt Byte für Byte original:

```bash
python3 logotool.py info logo1.bin
python3 logotool.py rebuild logo1.bin rebuilt.bin && cmp logo1.bin rebuilt.bin
python3 logotool.py replace logo1.bin logo_neu.bin 0,1,38 new_logo.png
```

3. Rettungsweg testen: Falls das Tablet mit dem neuen Logo nicht mehr bis Fastboot kommt, bleibt nur der BROM-Modus. Der war anfangs am fehlenden Preloader gescheitert (4.2.5), aber den habe ich inzwischen (`boot0.bin`). Also:

```powershell
python mtk.py ro 0x6400000 0x300000 C:\pixi-backup\logo\logo_brom.bin `
       --preloader C:\pixi-backup\twrp\boot0.bin --serialport COM3
```

Diesmal wurde der RAM korrekt eingerichtet (`M_EXT_RAM_RET : 0`, `M_EXT_RAM_SIZE : 0x40000000`, also 1 GB), aber der Vorgang blieb zweimal bei `DALegacy - Uploading stage 2...` hängen. Meine Vermutung war, dass der Windows-Seriell-Treiber mit den großen Datenblöcken nicht zurechtkommt. Ein zweiter Versuch mit der Linux-VM scheiterte wie zuvor am Durchreichen.

Es blieb also nur ein echtes Linux einzurichten. Ich habe einen Ubuntu-Live-Stick erstellt (Rufus), vorher mit `manage-bde -status C:` den BitLocker-Status geprüft (damit der Start vom Stick keine Wiederherstellungsabfrage auslöst):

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

Unter echtem Linux funktioniert mtkclient also vollständig. Damit kann ich selbst dann jede Partition über den BROM zurückschreiben, wenn weder Fastboot noch Recovery startet.

4. Flashen: Geschrieben habe ich über TWRP mit `dd`, weil ich dort vorher und nachher Prüfsummen bilden kann:

```powershell
Get-FileHash C:\pixi-backup\logo\logo_neu.bin -Algorithm MD5
# BA5FC977B7B936C33D4BAE55C106A6E1
.\adb push C:\pixi-backup\logo\logo_neu.bin /tmp/
.\adb shell md5sum /tmp/logo_neu.bin   # ba5fc977...
.\adb shell "dd if=/tmp/logo_neu.bin of=/dev/block/mmcblk0 bs=512 seek=204800 count=6144 conv=fsync"
.\adb shell sync
.\adb shell "dd if=/dev/block/mmcblk0 bs=512 skip=204800 count=6144 2>/dev/null | md5sum"   # ba5fc977...
```

Seitdem startet das Tablet mit meinem eigenen Logo.

<p align="center">
  <img src="images/bootlogo.png" width="250"><br>
  <i>Das neue Boot-Logo</i>
</p>

---

### 4.8 Weitere Formate und Texteditor (v1.1-v1.6)

MuPDF kann mehr als PDF. Mit wenig Aufwand kamen Bilder und CBZ (v1.1) sowie EPUB und TXT (v1.4) dazu. Für TXT-Dateien habe ich einen einfachen Editor mit Bildschirmtastatur gebaut (v1.5: Cursor setzen und neue Notiz anlegen, Markieren und Kopieren/Einfügen kamen in v1.8 dazu). Der Reader war damit bei Version 1.6 fertig.

<p align="center">
  <img src="images/editor.png" width="250"><br>
  <i>Texteditor</i>
</p>

---

### 4.9 Audio (v1.7)

Audio war der Teil, bei dem ich am meisten über das Gerät lernen musste, weil es keine dokumentierte Schnittstelle gibt. Getestet habe ich alles zuerst in TWRP mit kleinen, statisch gelinkten Testprogrammen, die ich per ADB nach `/tmp` kopiere. So bleibt das eigentliche System unberührt, bis eine Sache funktioniert.

#### 4.9.1 Kein ALSA-Gerät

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

ALSA ist im Kernel vorhanden, aber ohne Soundkarte. Auffällig war das Gerät `/dev/eac`. Die Suche nach diesem Namen führte zum Kernel-Quelltext eines eng verwandten Alcatel-Tablets mit demselben Chip ([mt8127/android_kernel_alcatel_ttab](https://github.com/mt8127/android_kernel_alcatel_ttab)). Dort liegt unter `drivers/misc/mediatek/sound/mt8127/` der zuständige Treiber (`AudDrv_Kernel.c`, `AudDrv_ioctl.h`, `AudDrv_Afe.h`, `AudDrv_Ana_6323.h`).

MediaTek benutzt hier einen eigenen, alten Audiotreiber statt ALSA. Er kann wenig:

- `ioctl` zum Lesen und Schreiben einzelner Register des Audio-Blocks im SoC ("AFE") und des Codecs, der im Power-Management-Chip MT6323 sitzt ("ANA") sowie für Takte, für einen Puffer im Audio-SRAM und für den Lautsprecherverstärker
- `write()` schiebt Samples in den Wiedergabepuffer
- `read()` holt aufgenommene Samples

Die eigentliche Logik, welche Register in welcher Reihenfolge, steckt nicht im Kernel, sondern in Androids proprietärer Audio-HAL im Userspace.

#### 4.9.2 Ein Kernel-Absturz durch bloßes Lesen

Der Treiber bietet eine Statusseite an. Der Versuch, sie zu lesen:

```sh
cat /proc/audio
```

Das Tablet fror ein und startete neu. Um zu sehen, wie weit der Kernel kam, habe ich in einem zweiten Fenster das Log live mitlaufen lassen und es noch einmal ausgelöst:

```powershell
.\adb shell cat /proc/kmsg       # window 2, keeps running until the crash
```

Die letzten Zeilen vor dem Einfrieren:

```
+AudDrv_Clk_On
[clkmux_enable_op]: mux->name=MT_MUX_AUDINTBUS
[clkmux_enable_op]: mux->name=MT_MUX_AUDIO
```

Der Kernel hängt also beim ersten Registerzugriff der Statusseite auf den Audio-Block. Unklar war damit, ob jeder Registerzugriff das Gerät einfriert oder nur diese Seite.

#### 4.9.3 Testprogramm `audprobe`

Das erste Testprogramm liest nur Schritt für Schritt mit einer Ausgabe vor jedem Schritt und einer Sekunde Pause. Friert das Gerät ein, weiß ich, wobei.

```powershell
.\adb push audprobe /tmp/
.\adb shell chmod 755 /tmp/audprobe
.\adb shell /tmp/audprobe
```

| Schritt | Zugriff | Ergebnis |
|---|---|---|
| 1 | `/dev/eac` öffnen | ok |
| 2 | Codec im PMIC: Chip-ID (0x100), `AUDTOP_CON0` (0x700) | `0x2023` (= MT6323), `0x6012` |
| 3 | Audio-Block im SoC: `AUDIO_TOP_CON0` (0x0), `AFE_DAC_CON0` (0x10) | `0x60004000`, `0` |
| 4 | fertig | kein Absturz |

Über die `ioctl`s sind Registerzugriffe also möglich, ohne dass das Gerät einfriert. Nur die Statusseite `/proc/audio` ist das Problem und die meide ich seitdem.

#### 4.9.4 Einschaltsequenzen

Um einen Ton zu erzeugen, müssen viele Register in der richtigen Reihenfolge gesetzt werden. Im Kernel steht das nicht und ein Datenblatt gibt es nicht.

Also las ich die Sequenzen aus Androids Audio-HAL heraus. Mein eigenes Systemabbild ist wegen der defekten eMMC unzuverlässig, aber vom verwandten Tablet (gleicher SoC, gleicher PMIC) gibt es das Stock-System auf GitHub. Ich brauche daraus eine einzige Datei:

```bash
git clone --depth 1 --filter=blob:none --no-checkout https://github.com/mt8127/ttab-system
cd ttab-system
git checkout HEAD -- system/lib/hw/audio.primary.mt8127.so

arm-linux-gnueabihf-objdump -T system/lib/hw/audio.primary.mt8127.so | c++filt | grep -E "AnalogOpen|SetAnalogReg|SetAfeReg"
arm-linux-gnueabihf-objdump -d system/lib/hw/audio.primary.mt8127.so > full.dis
```

Die Bibliothek enthält noch ihre C++-Symbolnamen. Interessant sind `AudioPlatformDevice::AnalogOpen`, `AudioMachineDevice::AnalogOpen` und die Funktionen von `AudioDigitalControl`. Sie rufen letztlich immer `SetAnalogReg(Adresse, Wert, Maske)` oder `SetAfeReg(Adresse, Wert, Maske)` auf und das sind die Register-`ioctl`s des Kerneltreibers.

Tausende Zeilen ARM-Assembler von Hand zu lesen wäre zu viel. Deshalb nutzte ich ein kleines Python-Skript (`ann.py`, rund 35 Zeilen): Es geht das Disassembly einer Funktion durch, merkt sich, welche Konstanten in die Register r0-r3 geladen werden (`mov`, `movw`/`movt`, `ldr` aus dem Literal-Pool) und gibt bei jedem Aufruf von `SetAnalogReg`/`SetAfeReg` und bei jedem `usleep` eine Zeile aus:

```
a0cc8 ANA_SET(0x10c,0x100,0x100)
a0cf0 ANA_SET(0x4024,?,0xffff)
a0d04 ANA_SET(0x4002,?,0xf)
a0d20 ANA_SET(0x4000,0x1,0x1)
```

Ausschnitt aus `AudioPlatformDevice::AnalogOpen`: Adresse im Code, dann Register, Wert und Maske. Ein `?` heißt, dass der Wert erst zur Laufzeit berechnet wird, zum Beispiel aus der Abtastrate.

Die Namen der Register kommen aus den Header-Dateien des Kernels. Die interne Verbindungsmatrix habe ich aus einer Tabelle in der HAL gelesen und gegen die Tabelle im Kernel-Quelltext geprüft.

#### 4.9.5 Testprogramm `audtest`

Das zweite Testprogramm spielt drei Sekunden lang einen 440-Hz-Ton. Der Ablauf, den ich so aus der HAL rekonstruiert habe:

| # | Schritt | Zugriffe (gekürzt) |
|---|---|---|
| 1 | Takte einschalten | ioctl `AUD_SET_CLOCK` (0x51), `AUD_SET_26MCLOCK` (0x52), `AUD_SET_ANA_CLOCK` (0x55) |
| 2 | Wiedergabepuffer anlegen und starten | ioctl `ALLOCATE_MEMIF_DL1` (0x10, 16 KB), `START_MEMIF_TYPE` (0x20) |
| 3 | Abtastrate und Verbindungen | AFE 0x014: Rate-Index 10 (48 kHz); 0x024 Bit 21 (I05->O03), 0x028 Bit 6 (I06->O04) |
| 4 | Interrupt nach je 1024 Samples | AFE 0x3A0, 0x3AC |
| 5 | Puffer vorfüllen | `write()` |
| 6 | Digitalteil im PMIC | ANA 0x010C, 0x4024, 0x4002, 0x4016 (Bit umschalten = Einstellungen übernehmen), 0x4000 |
| 7 | DAC-Pfad im SoC | AFE 0x108 = 0x83001802, 0x10C = 0xF74F0000, 0x034, 0x124, dann 0x010 \|= 3 (Wiedergabe + AFE an) |
| 8a | Kopfhörerverstärker | ANA 0x070C = 0xF7F2, 0x0700, 0x070A = 0x0014, 0x0708 = 0x007C, 10 ms warten, 0x070C = 0xF5BA, 0x070A = 0x2214 |
| 8b | Lautsprecher (Class-D im PMIC) | ANA 0x070E, 0x070C, 0x0052, 0x006A, dann ioctl `SET_SPEAKER_ON` (0xA1) |
| 9 | Samples schreiben | `write()` in einer Schleife |
| 10 | Alles in umgekehrter Reihenfolge ausschalten | |

```powershell
.\adb push audtest /tmp/
.\adb shell chmod 755 /tmp/audtest
.\adb shell /tmp/audtest hp       # headphones
.\adb shell /tmp/audtest spk      # speaker
```

Beides funktionierte beim ersten Versuch: sauberer Ton aus Kopfhörer und Lautsprecher. Ob ein Kopfhörer steckt, sagt `/sys/class/switch/h2w/state` (0 oder 1).

#### 4.9.6 Einbau in den Reader (v1.7)

Im Reader läuft die Wiedergabe in einem eigenen Thread: Er dekodiert und schreibt in `/dev/eac`, die Oberfläche schickt nur Befehle (Abspielen, Pause, Spulen, Stopp) und liest den Zustand. Als Decoder dienen kleine Ein-Datei-Bibliotheken (minimp3, dr_wav, stb_vorbis), später zusätzlich FFmpeg.

<p align="center">
  <img src="images/audio.png" width="250"><br>
  <i>Audio-Player</i>
</p>

Der erste Fehler zeigte sich. Im Reader kam kein Ton, aber in TWRP schon. Das Programm lief, zeigte die Zeit an, aber stumm. Im eigenen System gab es nämlich `/dev/eac` gar nicht. Der Stock-Kernel hat kein `devtmpfs` und in TWRP legt dessen `ueventd` die Gerätedatei an, aber bei mir niemand. Lösung (v1.7.1): `init` liest Major und Minor aus `/sys/class/misc/eac/dev` und legt den Knoten selbst an. Dazu kam ein kleines Protokoll, das sich über TWRP lesen lässt:
```powershell
.\adb shell cat /data/pixi-audio.log
```

Zweiter Fehler: Am Ende eines Lieds führte die Play-Taste zu "Datei lässt sich nicht öffnen". Ursache war ein `snprintf`, bei dem Quelle und Ziel derselbe Puffer waren, was undefiniertes Verhalten ist und den Dateipfad leerte. Also: Pfad zuerst in eine lokale Variable kopieren.

Letztlich, wenn zwei Befehle schnell hintereinander kamen (z.B. Titel wechseln und sofort abspielen), ging ein Befehl verloren, da es zwischen Oberfläche und Audio-Thread nur einen Befehlsplatz gab. Also baute ich eine kleine Warteschlange ein.

---

### 4.10 Video (v1.9)

Ich nutze FFmpeg für Medien. Einen Hardware-Decoder kann ich nicht nutzen, da der von MediaTek wieder an Android-Bibliotheken hängt. FFmpeg habe ich so klein wie möglich gebaut: statisch, nur die nötigen Container und Codecs, mit NEON-Optimierung (`build-ffmpeg.sh`, Anhang C):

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

`build.sh` linkt zusätzlich `-lavformat -lavcodec -lswscale -lswresample -lavutil` und entfernt mit `-s` die Symboltabelle. Das fertige `init` hat rund 7,4 MB und passt mit Kernel noch in die 16-MB-Partition.

Die Tonspur spielt die vorhandene Audio-Engine. Ihre Abspielposition ist die Uhr: dekodierte Position minus das, was noch im Audio-SRAM wartet. Ein eigener Video-Thread dekodiert nur die Bildspur und wartet mit jedem Bild, bis die Ton-Uhr dessen Zeitpunkt erreicht hat. Bilder, die zu spät fertig werden, werden übersprungen. Das fertige Bild landet in einem von zwei Puffern in Framebuffer-Größe, der Hauptthread kopiert es auf den Bildschirm und zeichnet die Bedienelemente darüber. Hat ein Video keine Tonspur, läuft die Audio-Engine mit Stille, damit es trotzdem eine Uhr gibt.

Als Nebeneffekt spielt der Audio-Player über FFmpeg jetzt auch M4A/AAC, FLAC und Opus, und Abtastraten, die der DAC nicht direkt kann, werden auf 48 kHz umgerechnet.

<p align="center">
  <img src="images/video.png" width="500"><br>
  <i>Video im Querformat</i>
</p>

---

### 4.11 Sprachmemos (v1.10)

Die Sequenzen habe ich mit derselben Methode aus der HAL gelesen. Das Testprogramm `mictest` nimmt vier Sekunden auf, zeigt die Pegel beider Kanäle, speichert eine WAV-Datei und spielt sie über den Lautsprecher ab.

```powershell
.\adb push mictest /tmp/
.\adb shell chmod 755 /tmp/mictest
.\adb shell /tmp/mictest
#   192000 frames. Level left: peak 108, avg 102 | right: peak 76, avg 71
```

Mit den Standardwerten der HAL kam nur ein DC-Offset an, kein Signal. Die HAL kennt mehrere Eingänge (eingebautes Mikrofon und Headset) und welcher zu diesem Gerät gehört, steht dort nicht eindeutig. Deshalb habe ich die Eingangswahl als Parameter eingebaut und einfach durchprobiert:

```powershell
.\adb shell /tmp/mictest 4 4      # 4 seconds, input select 4
#   192000 frames. Level left: peak 109, avg 102 | right: peak 8336, avg 179
.\adb pull /tmp/mic.wav
```

Ergebnis: Das eingebaute Mikrofon hängt am zweiten ADC-Kanal (rechts) mit der Eingangswahl 4 (PMIC-Register 0x0702, Bits 7-4).

Darauf baut die Sprachmemo-Funktion im Reader auf: Aufgenommen wird mit 48 kHz Stereo, gespeichert wird nur der rechte Kanal als 16-kHz-Mono-WAV (je drei Werte gemittelt). Der erste Test war sehr leise. Mit Nachbearbeitung: Ein Hochpass entfernt den DC-Offset des ADC, die ersten 0,2 Sekunden (Einschaltknacken) werden verworfen und beim Speichern wird die Aufnahme so verstärkt (bis Faktor 48), dass die lauteste Stelle knapp unter der Vollaussteuerung liegt.

---

### 4.12 Kamera (Zwischenstand)

Die Kamera ist der schwierigste Teil: MediaTek benutzt kein V4L2. Im Kernel stecken nur dünne Treiber, die gesamte Logik liegt in Android-Bibliotheken (`libcamdrv.so`, `libimageio_plat_drv.so`). Mein Ansatz war derselbe wie bei Audio: In kleinen, möglichst risikoarmen Schritten, jeder mit einem eigenen Testprogramm, das vorher alle Registerwerte sichert und am Ende zurückschreibt.

#### 4.12.1 Erkundung

```powershell
.\adb shell ls /proc/driver                       # camsensor, camio_reg, isp_reg, ...
.\adb shell "ls -l /dev | grep -i -E 'cam|isp|kd_|m4u|ion'"
#   camera-isp (235), camera-pipemgr (232), camera-sysram (234), kd_camera_hw (236), ion (10,62)
.\adb shell "grep -i -E 'ov[0-9]+.*(init|open)|gc[0-9]+.*(init|open)|sensorinit' /proc/kallsyms"
#   OV5670Open, OV5670_MIPI_RAW_SensorInit, OV2680Open, OV2680MIPISensorInit, kdGetSensorInitFuncList
```

Aus den Kernel-Symbolen ergibt sich: Verbaut sind ein OV5670 (Rückkamera, 5 MP) und ein OV2680 (Frontkamera, 2 MP). Die `ioctl`s des Sensortreibers (`/dev/kd_camera_hw`, Magic `'i'`) stehen im Kernel-Quelltext des verwandten Tablets.

#### 4.12.2 Schritt 0: Antworten die Sensoren?

`camprobe` wählt nacheinander die Sensortreiber aus und fragt per `CHECK_IS_ALIVE`, ob der Sensor seine Kennung über I2C liefert. Ergebnis: keine Antwort, im Kernel-Log `I2C send failed` und `Read Sensor ID Fail = 0x0000`.

Ein Kamerasensor antwortet erst, wenn er vom SoC einen Takt (MCLK) bekommt, und den schaltet unter Android die HAL ein, nicht der Kernel. Also `libcamdrv.so` disassemblieren und nachsehen, was `SeninfDrvImp::setTg1PhaseCounter` in die Register schreibt. Die Register des Kamera-Blocks lassen sich über `mmap` auf `/dev/camera-isp` erreichen.

`camprobe2` setzte diese Takt-Register und bekam trotzdem keine Antwort:

```
MCLK on: TOP=00000400 TG1_PH_CNT=20000001 TG1_SEN_CK=00010001
Main camera (rear)     driver 0: no answer
```

Beim zweiten Lesen (auch `SeninfDrvImp::init` und der Aufrufer in der Sensor-HAL) fand ich drei Unterschiede zu meinem Programm:

1. Die Taktquelle wird vorher über ein `ioctl` des ISP-Treibers auf 48 MHz gestellt (`ISP_SENSOR_FREQ_CTRL`), daraus wird durch Teilung der 24-MHz-Sensortakt.
2. Bit 31 im Phasenzähler-Register schaltet den Zähler überhaupt erst ein. Bei mir stand dort `0x20000001`, richtig ist `0xA0000001`.
3. Der Pin GPIO119 muss auf die Funktion "Kamera-Takt" geschaltet sein.

`camprobe3` mit diesen drei Korrekturen:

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

#### 4.12.3 Schritt 1: Sensor in den Vorschau-Modus

`camstream` öffnet den Sensor über den Kerneltreiber (Strom an, Initialisierungsregister), startet das Szenario "Vorschau" und liest das Register 0x0100 des Sensors, das Senden ein- und ausschaltet:

```powershell
.\adb shell /tmp/camstream           # OV5670: ID registers 56 70, streaming 0 before, 1 after
.\adb shell /tmp/camstream front     # OV2680: ID registers 26 80, streaming 1
```

Beide Sensoren senden.

#### 4.12.4 Schritt 2: Kommen die Bilder am Chip an?

Jetzt muss der Empfänger im SoC eingerichtet werden: die analoge MIPI-Schnittstelle samt Kalibrierung und das Sensor-Interface (CSI-2). Die Registerfolgen stammen wieder aus `libcamdrv.so`. Geprüft wird ohne Speicherzugriff: Der Empfänger hat Zähler und Statusregister, an denen man sieht, ob Pakete ankommen. Drei Versionen (`camseninf` 1-3) mit insgesamt sieben Varianten für Leitungsanzahl und Timing zeigten immer dasselbe: Kalibrierung in Ordnung, die Zustandsmaschine der Leitungen bewegt sich, aber Bildgröße 0, also kein einziges Paket.

Den entscheidenden Hinweis lieferte ein Register des Sensors selbst: 0x4800 steht auf `0x4C`, das heißt, der OV5670 sendet mit durchlaufendem Takt. Ein MIPI-Empfänger synchronisiert sich aber auf den Übergang der Taktleitung vom Ruhezustand in den Hochgeschwindigkeitsmodus. Wenn ich den Empfänger erst einschalte, während der Sensor schon sendet, sieht er diesen Übergang nie. Die Registerwerte waren also richtig, nur die Reihenfolge falsch.

`camseninf4` richtet zuerst den Empfänger ein und startet erst dann die Vorschau:

```
A: receiver first, then preview (original values)
   int=... short=00050000 ... 000d0000  hcnt=000003cc  s2c=051003cc
   <== packets are arriving!
```

`0x3CC` sind 972 Zeilen, `0x510` sind 1296 Spalten: Das Vorschaubild des OV5670 (1296 x 972) kommt vollständig am Chip an. Meine Vermutung, die Leitungsmaske müsse geändert werden, war falsch: Mit den Originalwerten der HAL funktioniert es, mit meinen "Korrekturen" kamen falsche Bildbreiten heraus.

#### 4.12.5 Was fehlt

Der nächste Schritt wäre es, die Bilder in den Arbeitsspeicher schreiben zu lassen (DMA) und dann aus den Rohdaten ein Foto zu rechnen. Die Register für Größe und Format des Ausgangs habe ich aus `libimageio_plat_drv.so` bereits entschlüsselt. Offen ist die große Konfigurationsfunktion des Bildprozessors (rund 5000 Befehle) und vor allem die Speicheradresse: Der Bildprozessor schreibt direkt in den RAM und eine falsche Adresse bringt das System zum Absturz. Der sichere Weg führt über die Speicherverwaltung des Kernels für Multimedia-Hardware (M4U).

---

### 4.13 Screenshots und SD-Karte (v1.11-v1.12)

Für die Bilder in diesem Bericht brauchte ich eine Screenshot-Funktion. Drückt man Power und Lauter gleichzeitig, liest `init` den Framebuffer aus und speichert ihn mit MuPDF als PNG im Ordner "Screenshots" der Bibliothek. Im Querformat wird das Bild dabei gedreht, damit es aufrecht ist. Damit nicht bei jedem Screenshot auch die Lautstärke steigt, wartet die Lauter-Taste 150 ms, ob noch Power dazukommt.

Mir fielen dabei ein paar Bugs auf, die ich korrigierte:

- Sehr lange Wörter in TXT- und EPUB-Dateien wurden am Rand abgeschnitten.
- Mit zwei Fingern im Video wurde der Bildschirm weiß, weil die Zoom-Geste auch dort aktiv war. Sie gilt jetzt nur noch beim Lesen.
- Die Info-Seite war im Querformat abgeschnitten.

Außerdem landeten Screenshots und neue Notizen im internen Speicher, den der PC über USB nicht sieht. Seit v1.12 kommen alle neuen Dateien und Ordner auf die SD-Karte, wenn eine eingesteckt ist. "Verschieben" bringt jetzt auch bestehende interne Dateien auf die Karte.

---

## 5 Endstand

**Was das System kann (Version 1.12):**

| Bereich | Stand |
|---|---|
| Start | Einschalten -> eigenes Boot-Logo -> Pixi-Reader (das eigene `init` läuft rund 2 Sekunden nach dem Kernelstart) |
| Dokumente | PDF, EPUB, TXT, CBZ, Bilder; Hoch- und Querformat, Zoom, Lesestand pro Buch |
| Bibliothek | Ordner, Umbenennen, Verschieben, Löschen, Suche, Bildschirmtastatur, Deutsch/Englisch |
| Texteditor | TXT-Dateien anlegen und bearbeiten, Markieren, Kopieren/Einfügen |
| Audio | MP3, WAV, OGG, M4A/AAC, FLAC, Opus; Lautsprecher und Kopfhörer; Wiedergabe läuft beim Lesen weiter |
| Video | MP4/MOV, MKV, AVI, MPEG-TS, MPEG, FLV; H.264, MPEG-4, MPEG-1/2; Software-Dekodierung, Bild synchron zum Ton |
| Aufnahme | Sprachmemos über das eingebaute Mikrofon (WAV, 16 kHz mono) |
| Speicher | interner Speicher (`/data`), microSD (FAT32), USB-Massenspeicher zum PC |
| Strom | Akkuanzeige, Helligkeit, Bildschirm aus/an, sauberes Ausschalten, Ladeanzeige im ausgeschalteten Zustand |
| Screenshots | Power + Lauter, PNG im Ordner "Screenshots", Hoch- und Querformat |
| Kamera | Sensoren erkannt und im Vorschau-Modus, Bilder kommen am Chip an, noch kein Foto |

<p align="center">
  <img src="images/about.png" width="250"><br>
  <i>Info-Seite mit Versionsnummer</i>
</p>

Der Entwicklungszyklus:

```
1. edit init.c
2. test on the PC:   PIXI_FAKEFB=screen.raw ... qemu-arm-static ./init    (view the image as PNG)
3. tablet:           volume up + power -> "Fastboot", then plug in the cable
4. PC (WSL):         ./build.sh flash
5. unplug the cable, switch the tablet on
```

Für Hardware-Experimente (Audio, Mikrofon, Kamera) dagegen: Tablet in TWRP starten, Kabel erst danach anstecken, Testprogramm mit `adb push` nach `/tmp`, `chmod 755`, ausführen, bei Bedarf `dmesg` ansehen. Erst was dort funktioniert, wandert in `init.c`.

---

## 6 Erkenntnisse

Nach dem Kernel braucht ein Betriebssystem erstaunlich wenig: Ein einziges Programm als PID 1 reicht, wenn es Gerätedateien anlegt, Dateisysteme einhängt, Tasten auswertet und sauber ausschaltet. Fast alles andere stellt der Kernel über Dateien in `/proc`, `/sys` und `/dev` bereit, vom Akku bis zum USB-Modus. Bei Android-Geräten steckt ein großer Teil der eigentlichen Treiberlogik allerdings nicht im Kernel, sondern in proprietären Bibliotheken. Wer ohne Android auskommen will, muss diese Logik rekonstruieren und mit undokumentierten Eigenheiten des Herstellers rechnen.

Aus Sicht der IT-Sicherheit ist vor allem der ungeschützte BROM interessant (`SBC`, `SLA` und `DAA` sind aus). Wer das Tablet in der Hand hat, kann mit frei verfügbarer Software den gesamten Flash lesen und schreiben, egal ob Bildschirmsperre oder gesperrter Bootloader. Der Schutz, den `fastboot oem unlock` durch das Löschen der Nutzerdaten bietet, lässt sich damit umgehen, die Daten wären nur noch durch eine Verschlüsselung geschützt. Auch die Hersteller-Treiber sind eine eigene Angriffsfläche. Sie geben direkten Zugriff auf Hardware-Register, und schon ein bloßer Lesezugriff auf `/proc/audio` bringt den Kernel zum Stillstand. Auf der PC-Seite hat sich die Vorsicht gelohnt: Für jeden Schritt gab es einen sauberen Weg, ohne Treiber aus unklarer Quelle und ohne Schutzfunktionen von Windows abzuschalten.

---

## 7 Offene Punkte

- **Kamera, Schritt 3 und 4:** Bilder per DMA in den Arbeitsspeicher schreiben lassen (sichere Adressvergabe über M4U, restliche Konfiguration des Bildprozessors) und aus den Rohdaten ein Farbbild rechnen. Ein möglicher Zwischenschritt wäre, die Register des Bildprozessors unter einem laufenden Original-Android auszulesen und mit meinen Werten zu vergleichen.
- **Frontkamera:** antwortet und sendet, der Empfängerpfad ist bisher nur für die Rückkamera eingerichtet.
- **Hardware-Videodekodierung:** nicht geplant, die Software-Dekodierung hat in meinen Tests gereicht.

---

## 8 Einsatz von KI

Das war mein erstes Projekt in diese Richtung, und am Anfang hatte ich von MediaTek, Bootloadern und Kernel-Schnittstellen wenig Ahnung. KI (Claude Opus 5.5) war dabei eine große Hilfe: bei der Recherche und Quellensuche, beim Auswerten von Logs und Disassembly, die oft hunderte Zeilen lang waren, und beim Schreiben der kleinen Analyse-Skripte. Auch bei `init.c` und besonders bei den Testprogrammen hat sie intensiv mitgeholfen, die Kommentare im Code sind komplett von ihr. Ausgeführt und am Tablet getestet habe ich alles selbst, und ich habe auch entschieden, was ich riskiere. Wenn etwas nicht ging, habe ich die Ausgaben mit der KI durchgearbeitet, bis klar war, woran es lag.

Den Bericht hat die KI auf Grammatik, Rechtschreibung und Beistriche durchgesehen, stellenweise den Ausdruck verbessert und Werte wie Partitionsoffsets gegengeprüft. Die englische Version ist komplett von der KI übersetzt, der Bericht war ohnehin schon fast mehr Arbeit als das Projekt.

---

## 9 Anhang

### A Partitionstabelle

Größen aus `fastboot getvar all`. Die Offsets sind aus den Größen aufsummiert. Die Werte für `boot`, `logo` und `custom` decken sich mit `/proc/dumchar_info` bzw. dem Backup. Der Preloader liegt nicht hier, sondern im Boot-Bereich `mmcblk0boot0`.

| Partition | Offset in `mmcblk0` | Größe | | Gerätedatei |
|---|---|---|---|---|
| `mbr` | 0x00000000 | 0x80000 | 0,5 MB | - |
| `ebr1` | 0x00080000 | 0x80000 | 0,5 MB | - |
| `pro_info` | 0x00100000 | 0x1000000 | 16 MB | - |
| `nvram` | 0x01100000 | 0x1800000 | 24 MB | - |
| `protect_f` | 0x02900000 | 0xA00000 | 10 MB | `mmcblk0p2` |
| `protect_s` | 0x03300000 | 0xA00000 | 10 MB | `mmcblk0p3` |
| `seccfg` | 0x03D00000 | 0x20000 | 128 KB | - |
| `uboot` (lk) | 0x03D20000 | 0x60000 | 384 KB | - |
| **`boot`** | 0x03D80000 | 0x1000000 | 16 MB | - |
| **`recovery`** | 0x04D80000 | 0x1000000 | 16 MB | - |
| `sec_ro` | 0x05D80000 | 0x600000 | 6 MB | `mmcblk0p4` |
| `misc` | 0x06380000 | 0x80000 | 0,5 MB | - |
| **`logo`** | 0x06400000 | 0x300000 | 3 MB | - |
| `ebr2` | 0x06700000 | 0x80000 | 0,5 MB | - |
| `custom` | 0x06780000 | 0x64000000 | 1600 MB | `mmcblk0p5` |
| `expdb` | 0x6A780000 | 0xA00000 | 10 MB | - |
| `tee1` | 0x6B180000 | 0x500000 | 5 MB | - |
| `tee2` | 0x6B680000 | 0x500000 | 5 MB | - |
| `system` | 0x6BB80000 | 0x2BC00000 | 700 MB | `mmcblk0p6` |
| `cache` | 0x97780000 | 0x10000000 | 256 MB | `mmcblk0p7` |
| `userdata` | 0xA7780000 | (Rest, ca. 12,7 GB) | | `mmcblk0p8` |

Von mir verändert: `boot` (eigenes System), `recovery` (TWRP), `logo` (eigenes Logo), `misc` (genullt), `cache` und `userdata` (neu formatiert). Alle anderen Partitionen sind im Originalzustand.

### B Sicherungen und Prüfsummen

| Datei | Inhalt | Größe (Bytes) | MD5 |
|---|---|---|---|
| `boot0.bin` | eMMC-Boot-Bereich 1 (Preloader) | 4 194 304 | `793528140f377c4325c83533541780ed` |
| `boot1.bin` | eMMC-Boot-Bereich 2 | 4 194 304 | `b5cfa9d6c8febd618f91ac2843d50a1c` |
| `user_head.bin` | `mmcblk0` von 0 bis 0x6780000 (alles vor `custom`, inkl. nvram, lk, boot, logo) | 108 527 616 | `349aebe4e8fc843c77edf91d081c4404` |
| `protect_f.img`, `protect_s.img` | p2, p3 | je 10 485 760 | auf Tablet und PC identisch |
| `sec_ro.img` | p4 | 6 291 456 | auf Tablet und PC identisch |
| `custom_final.img` | p5, Mehrheitsentscheid aus 3 Dumps | 1 677 721 600 | 774 Blöcke ohne Mehrheit (siehe `.bad.txt`) |
| `android_final.img` | p6, Mehrheitsentscheid aus 3 Dumps | 734 003 200 | 202 auffällige Blöcke |
| `logo1.bin` | Original-Logo-Partition | 3 145 728 | `6e2c0a45303b3fdb4bb6fea473c0cfb2` |
| `logo_neu.bin` | Logo-Partition mit eigenem Logo | 3 145 728 | `ba5fc977b7b936c33d4bae55c106a6e1` |
| `stock-boot.img` | Original-Boot-Image (Rückweg) | 16 777 216 | - |

### C Skripte

Die Skripte stehen hier so, wie sie im Projekt liegen.

**`mtkhdr.py`** (setzt den 512-Byte-MTK-Kopf vor Kernel oder Ramdisk):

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

**`build.sh`** (baut das Boot-Image und flasht es auf Wunsch):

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

**`build-ffmpeg.sh`** (kleine statische FFmpeg-Bibliothek für ARMv7 mit NEON):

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

Weitere Werkzeuge: `majority.py` (Mehrheitsentscheid über mehrere Dumps, 4.3.5), `logotool.py` (Logo-Partition zerlegen und bytegleich zusammensetzen, 4.7), `ann.py` (Registerzugriffe aus dem Disassembly der HAL ziehen, 4.9.4).

### D Verwendete Kernel-Schnittstellen

| Zweck | Schnittstelle |
|---|---|
| Bildschirm | `/dev/graphics/fb0` (29:0), 800 x 1280, BGRA, 3200 Bytes/Zeile; `FBIOPAN_DISPLAY` |
| Helligkeit | `/sys/class/leds/lcd-backlight/brightness` (0-255) |
| Touch | `/dev/input/event3` (`mtk-tpd`, Goodix GT9xx), Multitouch-Protokoll A |
| Touch aktivieren | `/data` einhängen, dann `1` nach `/sys/class/misc/tp_cfg/cfg_load_enable` |
| Tasten | Input-Gerät mit `KEY_POWER`, `KEY_VOLUMEUP`, `KEY_VOLUMEDOWN` (Tastentreiber `mtk-kpd`) |
| Akku | `/sys/class/power_supply/battery/capacity`, `.../status` |
| Boot-Modus | `/sys/class/BOOT/BOOT/boot/boot_mode` (0 = normal, 8 = Laden im ausgeschalteten Zustand) |
| Interner Speicher | `mmcblk0p8` (179:8) -> `/data`, ext4; `mmcblk0p7` (179:7) -> `/cache` |
| microSD | `/sys/block/mmcblk1/mmcblk1p1/dev` -> `mknod` -> `mount -t vfat -o utf8` |
| USB-Massenspeicher | `/sys/class/android_usb/android0/{enable,functions,f_mass_storage/lun/file}` |
| Audio | `/dev/eac` (misc 10:45, Nummer aus `/sys/class/misc/eac/dev`); ioctl-Magic `'C'`; `write()`/`read()` |
| Kopfhörer | `/sys/class/switch/h2w/state` |
| Kamera | `/dev/kd_camera_hw` (ioctl-Magic `'i'`), `/dev/camera-isp` (`mmap` der Register ab 0x15000000) |
| Kernel-Log | `/dev/kmsg` (schreiben), `klogctl()` (lesen), `/proc/last_kmsg` (Log des vorherigen Starts) |
| Ausschalten | `sync`, `umount`, `reboot(RB_POWER_OFF)` |

### E Tasten und Modi des Tablets

| Aktion | Ergebnis | USB-ID |
|---|---|---|
| Power | normaler Start -> Pixi-Reader | - |
| Power + Lauter (im laufenden System) | Screenshot | - |
| Lauter + Power beim Einschalten | Boot-Menü: Recovery (TWRP) / Fastboot / Normal (Lauter = weiter, Leiser = bestätigen) | Fastboot: `0BB4:0C01` |
| Leiser + Power bzw. Leiser beim Anstecken | MTK-Factory-Mode (chinesisches Menü) | - |
| ausgeschaltet, Lauter halten, Kabel anstecken | BROM-Modus (für mtkclient) | `0E8D:0003` |
| ausgeschaltet, Kabel anstecken | kurz Preloader, dann Lademodus | `0E8D:2000` |

Für Fastboot und TWRP das Kabel erst anstecken, nachdem der jeweilige Modus läuft.

### F Verwendete Software und Quellen

- mtkclient: <https://github.com/bkerler/mtkclient>
- UsbDk: <https://github.com/daynix/UsbDk>
- Android Platform-Tools (adb, fastboot) und Google USB Driver: <https://dl.google.com/android/repository/platform-tools-latest-windows.zip>, <https://dl.google.com/android/repository/usb_driver_r13-windows.zip>
- TWRP 3.0.2.0 (no touch) für das Pixi 3 (8): XDA-Forum, Thread "Alcatel OneTouch Pixi 3 (8) WiFi [Model 8070 mt8127] Custom Recovery TWRP 3.0.2.0"
- abootimg (Ubuntu-Paket), QEMU (`qemu-arm-static`), `gcc-arm-linux-gnueabihf`
- MuPDF 1.24.10: <https://github.com/ArtifexSoftware/mupdf>
- FFmpeg 7.1: <https://github.com/FFmpeg/FFmpeg>
- minimp3: <https://github.com/lieff/minimp3>, dr_wav: <https://github.com/mackron/dr_libs>, stb_vorbis: <https://github.com/nothings/stb>
- Kernel-Quelltext eines verwandten MT8127-Tablets: <https://github.com/mt8127/android_kernel_alcatel_ttab>
- Stock-System desselben Tablets (für die Audio- und Kamera-Bibliotheken): <https://github.com/mt8127/ttab-system>
