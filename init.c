// init.c – Pixi-Reader: minimal system running as PID 1 on the Alcatel Pixi 3 (8)
//          (model 8070, MT8127, ARMv7, stock kernel 3.10)
//
// Replaces Android completely: reads PDF/EPUB/TXT/CBZ (MuPDF), plays audio and video
// (FFmpeg, /dev/eac), records voice memos, handles microSD, USB mass storage,
// charging while powered off, screenshots (power + volume up) and a clean shutdown.
//
// Testing on the PC (no tablet, with qemu-arm):
//   PIXI_FAKEFB=screen.raw PIXI_BOOKS=books qemu-arm ./init
//   -> renders the library into an 800x1280 BGRA raw file
//   (PIXI_OPEN=<file> opens a book instead, PIXI_MENU=1 shows its menu,
//    PIXI_SHOT=1 also saves a screenshot into books/Screenshots)
//
// Build: see build.sh

#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/klog.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <math.h>
#include <unistd.h>

#include <mupdf/fitz.h>

#include "audio/pixi_audio_libs.h"
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
#include <libavutil/opt.h>
#include <libavutil/channel_layout.h>

#define MAX_INPUTS   10
#ifndef PAGES_FILE
#define PAGES_FILE   "/data/pixi-pages.txt"
#endif
#define BRIGHT_FILE  "/data/pixi-brightness.txt"
#ifndef FONT_FILE
#define FONT_FILE    "/data/pixi-fontsize.txt"
#endif
#define EM_MIN       70
#define EM_MAX       170
#define EM_DEFAULT   120
#define REFLOW_SCALE 2.22f
#ifndef LAST_FILE
#define LAST_FILE    "/data/pixi-last.txt"
#endif
#ifndef THUMB_DIR
#define THUMB_DIR    "/data/pixi-cache"
#endif
#define LANG_FILE    "/data/pixi-lang.txt"
#define ROT_FILE     "/data/pixi-rotation.txt"
#define BACKLIGHT    "/sys/class/leds/lcd-backlight/brightness"
#define BAT_CAP      "/sys/class/power_supply/battery/capacity"
#define BAT_STATUS   "/sys/class/power_supply/battery/status"

#define BAR_H        8
#define MENU_H       390
#define VERSION      "1.12"
#define SLIDER_X0    120
#define TALL_MAX     8000
#define SCROLL_SLOP  20
#define ZOOM_LEVEL   2.5f
#define ZOOM_MAX     4.0f
#define MAX_CONTACTS 10
#define REGION_NUM   3
#define REGION_DEN   2
#ifndef ZOOMLOG_FILE
#define ZOOMLOG_FILE "/data/pixi-zoomlog.txt"
#endif
#define PINCH_REST_MS 250
#define DTAP_MS      300
#define DTAP_DIST    80
#define TOUCHLOG_FILE "/data/pixi-touchlog.txt"
#define TOUCHLOG_MAX  3000

static int is_pid1;
static const char *lib_root = "/data/books";

/* ===================================================================== */
/*  Translations                                                        */
/* ===================================================================== */

enum lang { DE, EN, LANG_COUNT };

enum str {
    S_PAGE_OF, S_BATTERY, S_BATTERY_UNKNOWN, S_CHARGING, S_SLIDER_PAGE, S_SLIDER_LIGHT,
    S_LANG_BUTTON, S_ABOUT, S_NO_PDF, S_NO_PDF_HINT1, S_NO_PDF_HINT2,
    S_BTN_LANG, S_BTN_GOTO, S_BTN_ROTATE, S_GOTO_TITLE, S_ABOUT_DESC, S_ABOUT_HW, S_ABOUT_BUILT, S_TAP_CLOSE,
    S_LIBRARY, S_CONTINUE, S_BOOK_1, S_BOOKS_N, S_PAGE_OF_LONG, S_PAGE_N, S_PAGES_NEW, S_PAGE_1_NEW, S_NEW,
    S_OPEN_ERR, S_CHG_CHARGING, S_CHG_FULL, S_CHG_HINT, S_CHG_STARTING, S_EMPTY_LIB, S_EMPTY_HINT1, S_EMPTY_HINT2, S_SD_REMOVED, S_LANGUAGE, S_RENAME, S_MOVE, S_DELETE, S_CANCEL, S_NEW_FOLDER, S_DEL_BOOK_Q, S_DEL_DIR_Q,
    S_CANT_UNDO, S_MOVE_HERE, S_MOVE_TO, S_N_SELECTED, S_DEL_MULTI_Q, S_USB_TITLE, S_USB_WAIT, S_USB_ON, S_USB_HINT, S_DONE, S_USB_NOSD, S_USB_FAIL, S_SEARCH, S_SEARCH_HINT, S_SEARCH_NONE, S_READ_PCT, S_TOO_BIG, S_DISCARD_HINT, S_CREATE, S_FOLDER, S_NOTE, S_NEW_NOTE, S_POWER_Q, S_POWER_OFF, S_SHUTTING, S_EXISTS, S_FAILED, S_NO_SUBFOLDERS, S_COPY, S_CUT, S_PASTE, S_SELECT_ALL, S_MEMO, S_SAVED,
    S_SHOT_SAVED, S_SHOT_FAILED, S_MOVING,
    S_COUNT
};

// All UI strings in one place: [language][string]
static const char *tr_table[LANG_COUNT][S_COUNT] = {
    [DE] = {
        [S_PAGE_OF]      = "Seite %d / %d",
        [S_BATTERY]      = "Akku %d %%%s",
        [S_BATTERY_UNKNOWN] = "Akku ?",
        [S_CHARGING]     = " (lädt)",
        [S_SLIDER_PAGE]  = "Seite",
        [S_SLIDER_LIGHT] = "Licht",
        [S_LANG_BUTTON]  = "Sprache: Deutsch",
        [S_ABOUT]        = "Über",
        [S_NO_PDF]       = "Kein PDF gefunden",
        [S_NO_PDF_HINT1] = "Lege eine .pdf-Datei nach /data",
        [S_NO_PDF_HINT2] = "(per TWRP: adb push buch.pdf /data/)",
        [S_BTN_LANG]     = "Deutsch",
        [S_BTN_GOTO]     = "Seite …",
        [S_BTN_ROTATE]   = "Drehen",
        [S_GOTO_TITLE]   = "Gehe zu Seite",
        [S_ABOUT_DESC]   = "PDF-Reader als eigenes Mini-Betriebssystem",
        [S_ABOUT_HW]     = "Hardware",
        [S_ABOUT_BUILT]  = "Entwickelt Okt.-Dez. 2026",
        [S_TAP_CLOSE]    = "Tippen zum Schließen",
        [S_LIBRARY]      = "Bibliothek",
        [S_CONTINUE]     = "Weiterlesen",
        [S_BOOK_1]       = "1 Datei",
        [S_BOOKS_N]      = "%d Dateien",
        [S_PAGE_OF_LONG] = "Seite %d von %d",
        [S_PAGE_N]       = "Seite %d",
        [S_PAGES_NEW]    = "%d Seiten · neu",
        [S_PAGE_1_NEW]   = "1 Seite · neu",
        [S_NEW]          = "neu",
        [S_OPEN_ERR]     = "Datei lässt sich nicht öffnen",
        [S_CHG_CHARGING] = "Wird geladen",
        [S_CHG_FULL]     = "Voll geladen",
        [S_CHG_HINT]     = "Power-Taste lang drücken zum Einschalten",
        [S_CHG_STARTING] = "Startet …",
        [S_EMPTY_LIB]    = "Noch keine PDFs",
        [S_EMPTY_HINT1]  = "Kopiere PDFs auf die SD-Karte oder nach /data/books",
        [S_LANGUAGE]     = "Sprache",
        [S_RENAME]       = "Umbenennen",
        [S_MOVE]         = "Verschieben",
        [S_DELETE]       = "Löschen",
        [S_CANCEL]       = "Abbrechen",
        [S_NEW_FOLDER]   = "Neuer Ordner",
        [S_DEL_BOOK_Q]   = "„%s“ löschen?",
        [S_DEL_DIR_Q]    = "Ordner „%s“ löschen?",
        [S_CANT_UNDO]    = "Das kann nicht rückgängig gemacht werden.",
        [S_MOVE_HERE]    = "Hierher verschieben",
        [S_MOVE_TO]      = "Nach: %s",
        [S_N_SELECTED]   = "%d ausgewählt",
        [S_DEL_MULTI_Q]  = "%d Einträge löschen?",
        [S_USB_TITLE]    = "USB-Verbindung",
        [S_USB_WAIT]     = "Kabel mit dem PC verbinden …",
        [S_USB_ON]       = "Die SD-Karte ist am PC als Laufwerk sichtbar",
        [S_USB_HINT]     = "Zum Beenden am PC auswerfen oder „Fertig“ tippen",
        [S_DONE]         = "Fertig",
        [S_USB_NOSD]     = "Keine SD-Karte eingesteckt",
        [S_USB_FAIL]     = "USB-Speicher geht hier leider nicht",
        [S_SEARCH]       = "Suchen",
        [S_SEARCH_HINT]  = "Buch- oder Ordnernamen eingeben",
        [S_SEARCH_NONE]  = "Nichts gefunden",
        [S_READ_PCT]     = "%d %% gelesen",
        [S_TOO_BIG]      = "Datei zu groß zum Bearbeiten",
        [S_DISCARD_HINT] = "Nochmal auf X: Änderungen verwerfen",
        [S_COPY]         = "Kopieren",
        [S_CUT]          = "Ausschneiden",
        [S_PASTE]        = "Einfügen",
        [S_SELECT_ALL]   = "Alles",
        [S_CREATE]       = "Neu erstellen",
        [S_FOLDER]       = "Ordner",
        [S_NOTE]         = "Notiz",
        [S_MEMO]         = "Audio",
        [S_SAVED]        = "Gespeichert",
        [S_SHOT_SAVED]   = "Screenshot gespeichert",
        [S_SHOT_FAILED]  = "Screenshot fehlgeschlagen",
        [S_MOVING]       = "Wird verschoben …",
        [S_NEW_NOTE]     = "Neue Notiz",
        [S_POWER_Q]      = "Ausschalten?",
        [S_POWER_OFF]    = "Ausschalten",
        [S_SHUTTING]     = "Wird ausgeschaltet …",
        [S_EXISTS]       = "Diesen Namen gibt es hier schon",
        [S_FAILED]       = "Hat nicht geklappt: %s",
        [S_NO_SUBFOLDERS] = "Keine Unterordner",
        [S_SD_REMOVED]   = "SD-Karte wurde entfernt",
        [S_EMPTY_HINT2]  = "(per TWRP: adb push buch.pdf /data/books/)",
    },
    [EN] = {
        [S_PAGE_OF]      = "Page %d / %d",
        [S_BATTERY]      = "Battery %d %%%s",
        [S_BATTERY_UNKNOWN] = "Battery ?",
        [S_CHARGING]     = " (charging)",
        [S_SLIDER_PAGE]  = "Page",
        [S_SLIDER_LIGHT] = "Light",
        [S_LANG_BUTTON]  = "Language: English",
        [S_ABOUT]        = "About",
        [S_NO_PDF]       = "No PDF found",
        [S_NO_PDF_HINT1] = "Put a .pdf file into /data",
        [S_NO_PDF_HINT2] = "(via TWRP: adb push book.pdf /data/)",
        [S_BTN_LANG]     = "English",
        [S_BTN_GOTO]     = "Go to …",
        [S_BTN_ROTATE]   = "Rotate",
        [S_GOTO_TITLE]   = "Go to page",
        [S_ABOUT_DESC]   = "PDF reader as a tiny custom operating system",
        [S_ABOUT_HW]     = "Hardware",
        [S_ABOUT_BUILT]  = "Developed Oct-Dec 2026",
        [S_TAP_CLOSE]    = "Tap to close",
        [S_LIBRARY]      = "Library",
        [S_CONTINUE]     = "Continue reading",
        [S_BOOK_1]       = "1 file",
        [S_BOOKS_N]      = "%d files",
        [S_PAGE_OF_LONG] = "Page %d of %d",
        [S_PAGE_N]       = "Page %d",
        [S_PAGES_NEW]    = "%d pages · new",
        [S_PAGE_1_NEW]   = "1 page · new",
        [S_NEW]          = "new",
        [S_OPEN_ERR]     = "This file cannot be opened",
        [S_CHG_CHARGING] = "Charging",
        [S_CHG_FULL]     = "Fully charged",
        [S_CHG_HINT]     = "Hold the power button to turn on",
        [S_CHG_STARTING] = "Starting …",
        [S_EMPTY_LIB]    = "No PDFs yet",
        [S_EMPTY_HINT1]  = "Copy PDFs to the SD card or to /data/books",
        [S_LANGUAGE]     = "Language",
        [S_RENAME]       = "Rename",
        [S_MOVE]         = "Move",
        [S_DELETE]       = "Delete",
        [S_CANCEL]       = "Cancel",
        [S_NEW_FOLDER]   = "New folder",
        [S_DEL_BOOK_Q]   = "Delete “%s”?",
        [S_DEL_DIR_Q]    = "Delete folder “%s”?",
        [S_CANT_UNDO]    = "This cannot be undone.",
        [S_MOVE_HERE]    = "Move here",
        [S_MOVE_TO]      = "To: %s",
        [S_N_SELECTED]   = "%d selected",
        [S_DEL_MULTI_Q]  = "Delete %d items?",
        [S_USB_TITLE]    = "USB connection",
        [S_USB_WAIT]     = "Connect the cable to your PC …",
        [S_USB_ON]       = "The SD card shows up as a drive on your PC",
        [S_USB_HINT]     = "To finish, eject it on the PC or tap “Done”",
        [S_DONE]         = "Done",
        [S_USB_NOSD]     = "No SD card inserted",
        [S_USB_FAIL]     = "USB storage does not work here",
        [S_SEARCH]       = "Search",
        [S_SEARCH_HINT]  = "Type a book or folder name",
        [S_SEARCH_NONE]  = "Nothing found",
        [S_READ_PCT]     = "%d %% read",
        [S_TOO_BIG]      = "File too large to edit",
        [S_DISCARD_HINT] = "Tap X again to discard changes",
        [S_COPY]         = "Copy",
        [S_CUT]          = "Cut",
        [S_PASTE]        = "Paste",
        [S_SELECT_ALL]   = "All",
        [S_CREATE]       = "Create new",
        [S_FOLDER]       = "Folder",
        [S_NOTE]         = "Note",
        [S_MEMO]         = "Audio",
        [S_SAVED]        = "Saved",
        [S_SHOT_SAVED]   = "Screenshot saved",
        [S_SHOT_FAILED]  = "Screenshot failed",
        [S_MOVING]       = "Moving …",
        [S_NEW_NOTE]     = "New note",
        [S_POWER_Q]      = "Turn off?",
        [S_POWER_OFF]    = "Turn off",
        [S_SHUTTING]     = "Shutting down …",
        [S_EXISTS]       = "That name already exists here",
        [S_FAILED]       = "Failed: %s",
        [S_NO_SUBFOLDERS] = "No subfolders",
        [S_SD_REMOVED]   = "SD card was removed",
        [S_EMPTY_HINT2]  = "(via TWRP: adb push book.pdf /data/books/)",
    },
};

static enum lang cur_lang = DE;

static const char *tr(enum str id)
{
    return tr_table[cur_lang][id];
}

/* ===================================================================== */
/*  Logging                                                             */
/* ===================================================================== */

static int kmsg = -1;

static void log_msg(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n <= 0)
        return;
    if (n >= (int)sizeof buf)
        n = sizeof buf - 1;
    if (kmsg >= 0 && write(kmsg, buf, n) < 0) { /* ignore */ }
    if (!is_pid1) {
        const char *p = buf;
        if (p[0] == '<' && p[1] && p[2] == '>')
            p += 3;
        fputs(p, stderr);
    }
}

/* ===================================================================== */
/*  System                                                              */
/* ===================================================================== */

static void setup_fs(void)
{
    mkdir("/proc", 0755);
    mkdir("/sys", 0755);
    mkdir("/dev", 0755);
    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    if (mount("devtmpfs", "/dev", "devtmpfs", 0, NULL) != 0) {
        mount("tmpfs", "/dev", "tmpfs", 0, "mode=0755");
        mknod("/dev/kmsg", S_IFCHR | 0600, makedev(1, 11));
        mkdir("/dev/graphics", 0755);
        mknod("/dev/graphics/fb0", S_IFCHR | 0600, makedev(29, 0));
        mkdir("/dev/input", 0755);
        for (int i = 0; i < MAX_INPUTS; i++) {
            char path[32];
            snprintf(path, sizeof path, "/dev/input/event%d", i);
            mknod(path, S_IFCHR | 0600, makedev(13, 64 + i));
        }
    }
    kmsg = open("/dev/kmsg", O_WRONLY);
}

static void write_sysfs(const char *path, const char *val)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0)
        return;
    if (write(fd, val, strlen(val)) < 0)
        log_msg("<4>pixi: Schreiben nach %s fehlgeschlagen\n", path);
    close(fd);
}

static int read_int_file(const char *path, int fallback)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return fallback;
    int v;
    if (fscanf(f, "%d", &v) != 1)
        v = fallback;
    fclose(f);
    return v;
}

static void read_str_file(const char *path, char *out, size_t len)
{
    out[0] = 0;
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    if (fgets(out, len, f))
        out[strcspn(out, "\n")] = 0;
    fclose(f);
}

static void write_int_file(const char *path, int v)
{
    FILE *f = fopen(path, "w");
    if (!f)
        return;
    fprintf(f, "%d\n", v);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
}

static void write_str_file(const char *path, const char *s)
{
    char tmp[256];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f)
        return;
    fprintf(f, "%s\n", s);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    rename(tmp, path);
}

static int mount_block(int minor, const char *dir)
{
    char dev[32];
    snprintf(dev, sizeof dev, "/dev/block/mmcblk0p%d", minor);
    mkdir("/dev/block", 0755);
    mknod(dev, S_IFBLK | 0600, makedev(179, minor));
    mkdir(dir, 0771);
    if (mount(dev, dir, "ext4", MS_NOATIME, NULL) == 0)
        return 1;
    log_msg("<3>pixi: mount %s -> %s fehlgeschlagen\n", dev, dir);
    return 0;
}

/* ===================================================================== */
/*  Framebuffer                                                         */
/* ===================================================================== */

struct fb {
    int fd;
    uint8_t *mem;
    size_t size;
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;
};

static int fb_open(struct fb *f)
{
    if (getenv("PIXI_FAKEFB")) {
        memset(f, 0, sizeof *f);
        f->fd = -1;
        f->var.xres = 800;
        f->var.yres = 1280;
        f->var.bits_per_pixel = 32;
        f->var.red.offset = 16;  f->var.red.length = 8;
        f->var.green.offset = 8; f->var.green.length = 8;
        f->var.blue.offset = 0;  f->var.blue.length = 8;
        f->fix.line_length = 800 * 4;
        f->size = f->fix.line_length * 1280;
        f->mem = calloc(1, f->size);
        return f->mem ? 0 : -1;
    }

    const char *paths[] = { "/dev/graphics/fb0", "/dev/fb0" };
    f->fd = -1;
    for (unsigned i = 0; i < sizeof paths / sizeof paths[0] && f->fd < 0; i++)
        f->fd = open(paths[i], O_RDWR);
    if (f->fd < 0)
        return -1;
    if (ioctl(f->fd, FBIOGET_VSCREENINFO, &f->var) != 0 ||
        ioctl(f->fd, FBIOGET_FSCREENINFO, &f->fix) != 0)
        return -1;
    f->size = f->fix.smem_len;
    f->mem = mmap(NULL, f->size, PROT_READ | PROT_WRITE, MAP_SHARED, f->fd, 0);
    return f->mem == MAP_FAILED ? -1 : 0;
}

static uint32_t fb_color(const struct fb *f, uint8_t r, uint8_t g, uint8_t b)
{
    const struct fb_var_screeninfo *v = &f->var;
    uint32_t c = 0;
    c |= (uint32_t)(r >> (8 - v->red.length))   << v->red.offset;
    c |= (uint32_t)(g >> (8 - v->green.length)) << v->green.offset;
    c |= (uint32_t)(b >> (8 - v->blue.length))  << v->blue.offset;
    if (v->transp.length)
        c |= (0xFFu >> (8 - v->transp.length)) << v->transp.offset;
    else
        c |= 0xFF000000u;
    return c;
}

static void fb_rect(struct fb *f, int x0, int y0, int w, int h, uint32_t c)
{
    for (int y = y0; y < y0 + h; y++) {
        if (y < 0 || y >= (int)f->var.yres)
            continue;
        uint32_t *row = (uint32_t *)(f->mem + (size_t)y * f->fix.line_length);
        for (int x = x0; x < x0 + w; x++)
            if (x >= 0 && x < (int)f->var.xres)
                row[x] = c;
    }
}

// Blend a rectangle with a colour (alpha 0..255), e.g. to darken it
static void fb_blend(struct fb *f, int x0, int y0, int w, int h, uint32_t c, int alpha)
{
    for (int y = y0; y < y0 + h; y++) {
        if (y < 0 || y >= (int)f->var.yres)
            continue;
        uint32_t *row = (uint32_t *)(f->mem + (size_t)y * f->fix.line_length);
        for (int x = x0; x < x0 + w; x++) {
            if (x < 0 || x >= (int)f->var.xres)
                continue;
            uint32_t p = row[x], r = 0xFF000000u;
            for (int sh = 0; sh < 24; sh += 8) {
                int a = (p >> sh) & 0xFF, b = (c >> sh) & 0xFF;
                r |= (uint32_t)((a * (255 - alpha) + b * alpha) / 255) << sh;
            }
            row[x] = r;
        }
    }
}

static void fb_show(struct fb *f)
{
    if (f->fd < 0)
        return;
    f->var.xoffset = 0;
    f->var.yoffset = 0;
    ioctl(f->fd, FBIOPAN_DISPLAY, &f->var);
}

/* ===================================================================== */
/*  Touch                                                               */
/* ===================================================================== */

struct touch {
    int fd;
    int code_x, code_y;
    struct input_absinfo ax, ay;
    int x, y, have_x, have_y;
    // Multitouch protocol A: one finger per SYN_MT_REPORT, one frame per SYN_REPORT
    int mt;
    int cx, cy, hcx, hcy;
    int n;
    int px[MAX_CONTACTS], py[MAX_CONTACTS];
};

static int touch_probe(int fd, struct touch *t)
{
    const int codes[][2] = { { ABS_MT_POSITION_X, ABS_MT_POSITION_Y }, { ABS_X, ABS_Y } };
    for (int i = 0; i < 2; i++) {
        struct input_absinfo ax, ay;
        memset(&ax, 0, sizeof ax);
        memset(&ay, 0, sizeof ay);
        if (ioctl(fd, EVIOCGABS(codes[i][0]), &ax) == 0 &&
            ioctl(fd, EVIOCGABS(codes[i][1]), &ay) == 0 &&
            ax.maximum > ax.minimum && ay.maximum > ay.minimum) {
            memset(t, 0, sizeof *t);
            t->fd = fd;
            t->code_x = codes[i][0];
            t->code_y = codes[i][1];
            t->ax = ax;
            t->ay = ay;
            return 1;
        }
    }
    return 0;
}

static int touch_open_all(struct touch *ts)
{
    int n = 0;
    for (int i = 0; i < MAX_INPUTS; i++) {
        char path[32];
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0)
            continue;
        if (n < MAX_INPUTS && touch_probe(fd, &ts[n]))
            n++;
        else
            close(fd);
    }
    return n;
}

static int scale_abs(int v, const struct input_absinfo *a, int out)
{
    return (int)((long long)(v - a->minimum) * out / (a->maximum - a->minimum + 1));
}

/* ===================================================================== */
/*  Reader state                                                        */
/* ===================================================================== */

enum drag { DRAG_NONE, DRAG_PAGE, DRAG_BRIGHT, DRAG_FONT };
enum view { V_LIB, V_READER, V_PLAYER, V_VIDEO, V_REC };
enum sheet { SH_NONE, SH_KEYBOARD, SH_CONFIRM, SH_MOVE, SH_USB, SH_EDIT, SH_NEWCHOICE };
enum kbp { KB_NEWDIR, KB_RENAME, KB_SEARCH, KB_EDIT, KB_NEWNOTE };
#define MV_MAX 200
enum kind { E_CONTINUE, E_DIR, E_PDF };

// Library entry
struct entry {
    enum kind kind;
    char name[256];
    char path[512];
    char rel[512];
    int sd;
    int on_int, on_sd;
    long size;
    int nbooks;
    int pages;
    int last, opened;
    int permille;
    uint32_t *thumb;
    int tw, th;
    int thumb_tried, broken;
    int selected;
};

struct app {
    struct fb *fb;
    int W, H;
    int LW, LH;
    int rot;
    fz_matrix ctm;

    fz_context *ctx;
    fz_document *doc;
    fz_font *font;
    fz_pixmap *screen;
    uint8_t *pagebuf;

    char path[512];
    int page, pages;
    int reflow;
    int em10;
    int drag_em;
    int scroll;
    int page_h;
    int scroll_to_end;

    // Landscape: whole page rendered once, already rotated by 90°.
    // Each row of tall is one physical display row; scrolling copies only part of each row.
    uint8_t *tall;
    int tall_cols;

    // Gestures
    int down_x, down_y;
    int down_scroll;
    int scrolling;
    int tap_pending;

    // Zoom
    float zoom;
    float s0, ox0, oy0;
    uint8_t *zbuf;
    int zw, zh;
    int rx, ry, rw, rh;
    float pw, ph;
    int *sxt, *syt;
    int zx, zy;
    int down_zx, down_zy;

    // Two-finger zoom (pinch)
    int pinching;
    float pinch_d0;
    float pinch_f;
    float pinch_m0x, pinch_m0y;
    float pinch_mx, pinch_my;
    float pinch_u, pinch_v;
    float pinch_z0;
    int pinch_frames;
    long pinch_tsum, pinch_tmax, last_render_ms;
    int zrot;
    int *ct;
    fz_display_list *dlist;
    int dlist_page;
    fz_rect pbox;

    // Double tap: a tap waits DTAP_MS for a second one
    int tap_waiting;
    int tap_x, tap_y;
    long tap_ms;

    // Library
    enum view view;
    char lib_dir[512];
    int qs;
    long down_ms;
    // Library management
    enum sheet sheet;
    int selmode;
    char usb_last_state[32];
    int pw_ask;
    // TXT editor
    char *ed_buf;
    int ed_len, ed_cap, ed_cur, ed_top, ed_dirty, ed_cancel_armed, ed_bom, ed_crlf;
    int *ed_lines, ed_nlines, ed_lcap;
    int ed_new;
    int screen_off;
    struct entry sel;
    char kb_buf[256];
    int kb_shift, kb_purpose, kb_hl;
    int kb_cur;
    int kb_sym;
    int kb_field_drag;
    int np_cur;
    int np_drag, ed_drag;
    int ed_sel;
    int ed_seldrag, ed_ws, ed_we;
    int ed_pmenu;
    int ed_tap_on_cursor;
    int kb_hidden;
    int sr_scroll, sr_hl;
    char mv_rel[512];
    char mv_names[MV_MAX][256];
    int mv_n, mv_scroll, mv_hl;
    struct entry *ent;
    int nent;
    int lib_scroll;
    int lib_hl;
    char toast[96];
    char pl_path[512];
    int pl_drag;
    long pl_seek_ms;
    long vol_until;
    int vo_on;
    int vo_was_playing;
    long vo_until;
    int vol_dirty;
    long au_saved;
    long rep_at;
    int rep_kind, rep_x, rep_y, rep_np;
    int vol_held;
    long vol_rep_at;
    int vol_before;
    int vol_pending;
    long shot_until;
    int shot_ok;

    int menu;
    int about;
    int numpad;
    char np_buf[8];
    enum drag drag;
    int drag_page;
    int brightness;

    uint32_t c_white, c_black, c_grey, c_light, c_panel, c_button, c_blue, c_orange;
};

/* ---------- Orientation ---------- */

// Landscape = image rotated by 90°: logical (lx, ly) is drawn at
// px = W - ly, py = lx.
static void set_rotation(struct app *a, int rot)
{
    a->rot = rot;
    a->LW = rot ? a->H : a->W;
    a->LH = rot ? a->W : a->H;
    a->ctm = rot ? fz_make_matrix(0, 1, -1, 0, a->W, 0) : fz_identity;
}

static void ui_blend(struct app *a, int x, int y, int w, int h, uint32_t c, int alpha)
{
    if (a->rot)
        fb_blend(a->fb, a->W - (y + h), x, h, w, c, alpha);
    else
        fb_blend(a->fb, x, y, w, h, c, alpha);
}

// Draw a rectangle in logical coordinates
static void ui_rect(struct app *a, int x, int y, int w, int h, uint32_t c)
{
    if (a->rot)
        fb_rect(a->fb, a->W - (y + h), x, h, w, c);
    else
        fb_rect(a->fb, x, y, w, h, c);
}

// Convert a physical touch position to logical coordinates
static void touch_to_logical(struct app *a, int px, int py, int *lx, int *ly)
{
    if (a->rot) {
        *lx = py;
        *ly = a->W - 1 - px;
    } else {
        *lx = px;
        *ly = py;
    }
}

/* ---------- Text (via MuPDF, straight into the framebuffer) ---------- */

static float text_width(struct app *a, const char *s, float size)
{
    float w = 0;
    fz_context *ctx = a->ctx;
    const char *p = s;
    while (*p) {
        int c;
        p += fz_chartorune(&c, p);
        int gid = fz_encode_character(ctx, a->font, c);
        w += fz_advance_glyph(ctx, a->font, gid, 0) * size;
    }
    return w;
}

// Draw text with its baseline at (x, y) in logical coordinates; rgb as 0xRRGGBB
static void draw_text(struct app *a, float x, float y, float size, uint32_t rgb, const char *s)
{
    fz_context *ctx = a->ctx;
    fz_text *text = NULL;
    fz_device *dev = NULL;
    fz_var(text);
    fz_var(dev);
    float color[3] = { ((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f };

    fz_try(ctx) {
        text = fz_new_text(ctx);
        fz_matrix trm = fz_make_matrix(size, 0, 0, -size, x, y);
        fz_show_string(ctx, text, a->font, trm, s, 0, 0, FZ_BIDI_LTR, FZ_LANG_UNSET);
        dev = fz_new_draw_device(ctx, fz_identity, a->screen);
        fz_fill_text(ctx, dev, text, a->ctm, fz_device_rgb(ctx), color, 1, fz_default_color_params);
        fz_close_device(ctx, dev);
    }
    fz_always(ctx) {
        fz_drop_device(ctx, dev);
        fz_drop_text(ctx, text);
    }
    fz_catch(ctx) {
        log_msg("<4>pixi: Text: %s\n", fz_caught_message(ctx));
    }
}

static void draw_centered(struct app *a, int y, float size, uint32_t rgb, const char *s)
{
    draw_text(a, (a->LW - text_width(a, s, size)) / 2, y, size, rgb, s);
}

/* ---------- Books and saved state ---------- */

// Pages file, one line per book: "<position> <path>". For fixed-page books
// (PDF, images) the position is the page number; for reflowed books (EPUB, TXT) it is
// "R<chapter>.<fraction of chapter x10000>:<per mille>", because their page count
// depends on font size and orientation.
static int split_line(const char *line, char *pos, size_t poslen, char *path, size_t pathlen)
{
    const char *sp = strchr(line, ' ');
    if (!sp || sp == line)
        return 0;
    snprintf(pos, poslen, "%.*s", (int)(sp - line), line);
    snprintf(path, pathlen, "%s", sp + 1);
    path[strcspn(path, "\n")] = 0;
    return 1;
}

static int find_saved_pos(const char *path, char *pos, size_t poslen)
{
    FILE *f = fopen(PAGES_FILE, "r");
    if (!f)
        return 0;
    char line[700], p[40], saved[600];
    int found = 0;
    while (fgets(line, sizeof line, f))
        if (split_line(line, p, sizeof p, saved, sizeof saved) && strcmp(saved, path) == 0) {
            snprintf(pos, poslen, "%s", p);
            found = 1;
        }
    fclose(f);
    return found;
}

// Saved page of a book; *found = whether an entry exists
static int find_saved_page(const char *path, int *found)
{
    char pos[40];
    *found = find_saved_pos(path, pos, sizeof pos);
    return *found && pos[0] != 'R' && pos[0] != 'A' ? atoi(pos) : 0;
}

// Reading position of a reflowed book (EPUB/TXT); 1 = found
static int find_saved_reflow(const char *path, int *chapter, int *frac, int *permille)
{
    char pos[40];
    if (!find_saved_pos(path, pos, sizeof pos) || pos[0] != 'R')
        return 0;
    return sscanf(pos, "R%d.%d:%d", chapter, frac, permille) == 3;
}

static int load_last_page(const char *path)
{
    int found;
    return find_saved_page(path, &found);
}

static int page_known(const char *path)
{
    int found;
    find_saved_page(path, &found);
    return found;
}

// Book renamed/moved: carry over its saved page and "last read"
static void pages_rename(const char *from, const char *to)
{
    FILE *f = fopen(PAGES_FILE, "r");
    if (f) {
        char *buf = NULL;
        size_t len = 0;
        FILE *mem = open_memstream(&buf, &len);
        char line[700], p[40], saved[600];
        while (fgets(line, sizeof line, f)) {
            if (split_line(line, p, sizeof p, saved, sizeof saved) && strcmp(saved, from) == 0)
                fprintf(mem, "%s %s\n", p, to);
            else
                fputs(line, mem);
        }
        fclose(mem);
        fclose(f);
        FILE *o = fopen(PAGES_FILE ".tmp", "w");
        if (o) {
            fwrite(buf, 1, len, o);
            fflush(o);
            fsync(fileno(o));
            fclose(o);
            rename(PAGES_FILE ".tmp", PAGES_FILE);
        }
        free(buf);
    }
    char last[512];
    read_str_file(LAST_FILE, last, sizeof last);
    if (strcmp(last, from) == 0)
        write_str_file(LAST_FILE, to);
}

// Audio position: "A<ms>:<length ms> <path>"; 1 = found
static int find_saved_audio(const char *path, long *ms, long *len)
{
    char pos[40];
    *ms = *len = 0;
    if (!find_saved_pos(path, pos, sizeof pos) || pos[0] != 'A')
        return 0;
    return sscanf(pos, "A%ld:%ld", ms, len) == 2;
}

// Save an entry's position: rewrite the file, replacing its own line
static void save_pos_line(const char *path, const char *pos)
{
    char *keep = NULL;
    size_t keep_len = 0;
    FILE *f = fopen(PAGES_FILE, "r");
    if (f) {
        FILE *mem = open_memstream(&keep, &keep_len);
        char line[700], p[40], saved[600];
        while (fgets(line, sizeof line, f)) {
            if (split_line(line, p, sizeof p, saved, sizeof saved) && strcmp(saved, path) == 0)
                continue;
            fputs(line, mem);
        }
        fclose(mem);
        fclose(f);
    }
    f = fopen(PAGES_FILE ".tmp", "w");
    if (f) {
        if (keep)
            fwrite(keep, 1, keep_len, f);
        fprintf(f, "%s %s\n", pos, path);
        fflush(f);
        fsync(fileno(f));
        fclose(f);
        rename(PAGES_FILE ".tmp", PAGES_FILE);
    }
    free(keep);
}

static void save_audio_pos(const char *path, long ms, long len)
{
    if (!path[0])
        return;
    char pos[40];
    snprintf(pos, sizeof pos, "A%ld:%ld", ms, len);
    save_pos_line(path, pos);
}

// Save the current book's page
static void reflow_pos(const struct app *a, int *chapter, int *frac);

static void save_last_page(const struct app *a)
{
    char *keep = NULL;
    size_t keep_len = 0;
    FILE *f = fopen(PAGES_FILE, "r");
    if (f) {
        FILE *mem = open_memstream(&keep, &keep_len);
        char line[700], p[40], saved[600];
        while (fgets(line, sizeof line, f)) {
            if (split_line(line, p, sizeof p, saved, sizeof saved) && strcmp(saved, a->path) == 0)
                continue;
            fputs(line, mem);
        }
        fclose(mem);
        fclose(f);
    }

    // Write a new file first and then rename it, so the list is never
    // half-written if the battery dies.
    f = fopen(PAGES_FILE ".tmp", "w");
    if (f) {
        if (keep)
            fwrite(keep, 1, keep_len, f);
        if (a->reflow) {
            int ch, frac;
            reflow_pos(a, &ch, &frac);
            fprintf(f, "R%d.%d:%d %s\n", ch, frac,
                    a->pages > 1 ? a->page * 1000 / (a->pages - 1) : 0, a->path);
        } else
            fprintf(f, "%d %s\n", a->page, a->path);
        fflush(f);
        fsync(fileno(f));
        fclose(f);
        rename(PAGES_FILE ".tmp", PAGES_FILE);
    }
    free(keep);
}

static void set_brightness(struct app *a, int v)
{
    if (v < 10) v = 10;
    if (v > 255) v = 255;
    a->brightness = v;
    char buf[8];
    snprintf(buf, sizeof buf, "%d", v);
    write_sysfs(BACKLIGHT, buf);
}

/* ---------- Page rendering ---------- */

// Parse each page once and keep a display list; zoomed renders are much faster
static fz_display_list *get_dlist(struct app *a)
{
    fz_context *ctx = a->ctx;
    if (a->dlist && a->dlist_page == a->page)
        return a->dlist;
    fz_drop_display_list(ctx, a->dlist);
    a->dlist = NULL;
    fz_page *page = fz_load_page(ctx, a->doc, a->page);
    fz_try(ctx) {
        a->pbox = fz_bound_page(ctx, page);
        a->dlist = fz_new_display_list_from_page(ctx, page);
        a->dlist_page = a->page;
    }
    fz_always(ctx)
        fz_drop_page(ctx, page);
    fz_catch(ctx)
        fz_rethrow(ctx);
    return a->dlist;
}

static void render_page(struct app *a, int show_busy)
{
    fz_context *ctx = a->ctx;
    int LW = a->LW, LH = a->LH - BAR_H;

    if (show_busy) {
        ui_rect(a, a->LW - 40, 10, 30, 30, a->c_orange);
        fb_show(a->fb);
    }

    fz_pixmap *pix = NULL;
    fz_device *dev = NULL;
    fz_var(pix);
    fz_var(dev);

    fz_try(ctx) {
        fz_display_list *list = get_dlist(a);
        fz_rect b = a->pbox;
        float bw = b.x1 - b.x0, bh = b.y1 - b.y0;
        a->pw = bw;
        a->ph = bh;
        fz_matrix m;

        if (!a->rot) {
            // Portrait: fit the whole page, centred in pagebuf
            float s = fz_min(LW / bw, LH / bh);
            a->page_h = (int)(bh * s);
            a->scroll = 0;
            pix = fz_new_pixmap_with_data(ctx, fz_device_bgr(ctx), a->W, a->H, NULL, 1,
                                          a->W * 4, a->pagebuf);
            fz_clear_pixmap_with_value(ctx, pix, 0xFF);
            m = fz_scale(s, s);
            m = fz_pre_translate(m, -b.x0, -b.y0);
            m = fz_concat(m, fz_translate((LW - bw * s) / 2, (LH - bh * s) / 2));
            a->s0 = s;
            a->ox0 = (LW - bw * s) / 2;
            a->oy0 = (LH - bh * s) / 2;
        } else {
            // Landscape: full width; the whole page goes into the tall buffer
            float s = LW / bw;
            a->page_h = (int)(bh * s);
            if (a->page_h > TALL_MAX) {
                s = (float)TALL_MAX / bh;
                a->page_h = TALL_MAX;
            }
            int cols = a->page_h > a->W ? a->page_h : a->W;
            uint8_t *nt = realloc(a->tall, (size_t)cols * a->H * 4);
            if (!nt)
                fz_throw(ctx, FZ_ERROR_GENERIC, "kein Speicher für Querformat");
            a->tall = nt;
            a->tall_cols = cols;

            int max_scroll = cols - a->W;
            if (a->scroll_to_end)
                a->scroll = max_scroll;
            if (a->scroll > max_scroll) a->scroll = max_scroll;
            if (a->scroll < 0) a->scroll = 0;

            pix = fz_new_pixmap_with_data(ctx, fz_device_bgr(ctx), cols, a->H, NULL, 1,
                                          cols * 4, a->tall);
            fz_clear_pixmap_with_value(ctx, pix, 0xFF);
            float pad = (cols - a->page_h) / 2.0f;
            a->s0 = s;
            a->ox0 = 0;
            a->oy0 = pad;
            m = fz_scale(s, s);
            m = fz_pre_translate(m, -b.x0, -b.y0);
            m = fz_concat(m, fz_translate(0, pad));
            m = fz_concat(m, fz_make_matrix(0, 1, -1, 0, cols, 0));
        }
        a->scroll_to_end = 0;

        dev = fz_new_draw_device(ctx, fz_identity, pix);
        fz_run_display_list(ctx, list, dev, m, fz_infinite_rect, NULL);
        fz_close_device(ctx, dev);
    }
    fz_always(ctx) {
        fz_drop_device(ctx, dev);
        fz_drop_pixmap(ctx, pix);
    }
    fz_catch(ctx) {
        log_msg("<3>pixi: Seite %d: %s\n", a->page + 1, fz_caught_message(ctx));
    }
}

/* ---------- Screen composition ---------- */

static int slider_x1(struct app *a)
{
    return a->LW - 40;
}

static void draw_slider(struct app *a, int y, float frac)
{
    int x0 = SLIDER_X0, x1 = slider_x1(a);
    int kx = x0 + (int)((x1 - x0) * frac);
    ui_rect(a, x0, y - 4, x1 - x0, 8, a->c_grey);
    ui_rect(a, x0, y - 4, kx - x0, 8, a->c_blue);
    ui_rect(a, kx - 16, y - 24, 32, 48, a->c_white);
}

static void draw_button(struct app *a, int x, int y, int w, int h, const char *label, float size)
{
    ui_rect(a, x, y, w, h, a->c_button);
    float tw = text_width(a, label, size);
    draw_text(a, x + (w - tw) / 2, y + h / 2 + size * 0.35f, size, 0xFFFFFF, label);
}

// Menu button row: three buttons of equal width
#define MENU_BTN_Y   295
#define MENU_BTN_H   70
static void button_geom(struct app *a, int i, int *x, int *w)
{
    int gap = 20, total = a->LW - 60;
    *w = (total - 2 * gap) / 3;
    *x = 30 + i * (*w + gap);
}

// Thick line in logical coordinates (for the Union Jack diagonals)
static void ui_line(struct app *a, int x0, int y0, int x1, int y1, int w, uint32_t c,
                    int cx, int cy, int cw, int ch)
{
    int dx = x1 - x0, dy = y1 - y0;
    int steps = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
    if (steps == 0)
        steps = 1;
    for (int i = 0; i <= steps; i++) {
        int x = x0 + dx * i / steps - w / 2, y = y0 + dy * i / steps - w / 2;
        int rx0 = x < cx ? cx : x, ry0 = y < cy ? cy : y;
        int rx1 = x + w > cx + cw ? cx + cw : x + w, ry1 = y + w > cy + ch ? cy + ch : y + w;
        if (rx1 > rx0 && ry1 > ry0)
            ui_rect(a, rx0, ry0, rx1 - rx0, ry1 - ry0, c);
    }
}

// Austria: red-white-red
static void draw_flag_at(struct app *a, int x, int y, int w, int h)
{
    uint32_t red = fb_color(a->fb, 0xC8, 0x10, 0x2E);
    ui_rect(a, x, y, w, h / 3, red);
    ui_rect(a, x, y + h / 3, w, h - 2 * (h / 3), a->c_white);
    ui_rect(a, x, y + h - h / 3, w, h / 3, red);
}

// United Kingdom: simplified Union Jack
static void draw_flag_uk(struct app *a, int x, int y, int w, int h)
{
    uint32_t blue = fb_color(a->fb, 0x01, 0x21, 0x69);
    uint32_t red  = fb_color(a->fb, 0xC8, 0x10, 0x2E);
    ui_rect(a, x, y, w, h, blue);
    ui_line(a, x, y, x + w, y + h, h / 5, a->c_white, x, y, w, h);
    ui_line(a, x + w, y, x, y + h, h / 5, a->c_white, x, y, w, h);
    ui_line(a, x, y, x + w, y + h, h / 15 + 1, red, x, y, w, h);
    ui_line(a, x + w, y, x, y + h, h / 15 + 1, red, x, y, w, h);
    ui_rect(a, x + w / 2 - h / 6, y, h / 3, h, a->c_white);
    ui_rect(a, x, y + h / 2 - h / 6, w, h / 3, a->c_white);
    ui_rect(a, x + w / 2 - h / 10, y, h / 5, h, red);
    ui_rect(a, x, y + h / 2 - h / 10, w, h / 5, red);
}

// Language button: both flags, the active one highlighted, the other dimmed
static void draw_lang_button(struct app *a, int x, int y, int w, int h)
{
    ui_rect(a, x, y, w, h, a->c_button);
    int fw = 66, fh = 40, gap = 24;
    int fx = x + (w - 2 * fw - gap) / 2, fy = y + (h - fh) / 2;
    for (int i = 0; i < 2; i++) {
        int bx = fx + i * (fw + gap);
        if ((int)cur_lang == i)
            ui_rect(a, bx - 4, fy - 4, fw + 8, fh + 8, a->c_white);
        if (i == DE)
            draw_flag_at(a, bx, fy, fw, fh);
        else
            draw_flag_uk(a, bx, fy, fw, fh);
        if ((int)cur_lang != i)
            ui_blend(a, bx, fy, fw, fh, a->c_button, 150);
    }
}

// Shorten text with "…" until it fits into maxw
static void fit_text(struct app *a, const char *in, char *out, size_t len, float size, float maxw)
{
    snprintf(out, len, "%s", in);
    size_t n;
    if (text_width(a, out, size) <= maxw)
        return;
    while ((n = strlen(out)) > 0) {
        do { n--; } while (n > 0 && (out[n] & 0xC0) == 0x80);
        out[n] = 0;
        char tmp[520];
        snprintf(tmp, sizeof tmp, "%s…", out);
        if (text_width(a, tmp, size) <= maxw) {
            snprintf(out, len, "%.*s", (int)len - 1, tmp);
            return;
        }
    }
}

/* ---------- Supported files ---------- */
//
// Besides PDF, MuPDF handles images and CBZ (ZIP of images, one page per file).

static const char *doc_exts[] = { ".pdf", ".cbz", ".png", ".jpg", ".jpeg", ".epub", ".txt",
                                   ".mp3", ".wav", ".ogg", ".m4a", ".aac", ".flac", ".opus",
                                   ".mp4", ".m4v", ".mkv", ".avi", ".mov", ".ts", ".mpg", ".mpeg", ".flv" };

// Length of the extension incl. the dot if it is supported, otherwise 0
static size_t doc_ext_len(const char *name)
{
    size_t len = strlen(name);
    for (unsigned i = 0; i < sizeof doc_exts / sizeof doc_exts[0]; i++) {
        size_t e = strlen(doc_exts[i]);
        if (len > e && strcasecmp(name + len - e, doc_exts[i]) == 0)
            return e;
    }
    return 0;
}

// Hide only real system entries; own files starting with a dot stay visible
static int is_hidden_name(const char *n)
{
    if (strcmp(n, ".") == 0 || strcmp(n, "..") == 0 || strncmp(n, "._", 2) == 0)
        return 1;
    static const char *sys[] = { ".Trash", ".Spotlight-V100", ".fseventsd", ".thumbnails",
                                 ".android_secure", ".DS_Store" };
    for (unsigned i = 0; i < sizeof sys / sizeof sys[0]; i++)
        if (strncmp(n, sys[i], strlen(sys[i])) == 0)
            return 1;
    return 0;
}

static int is_txt_name(const char *name)
{
    size_t n = strlen(name);
    return n > 4 && strcasecmp(name + n - 4, ".txt") == 0;
}

// EPUB and TXT are reflowed (no fixed pages)
static int is_reflow_name(const char *name)
{
    size_t n = strlen(name);
    return (n > 5 && strcasecmp(name + n - 5, ".epub") == 0) || is_txt_name(name);
}

static int is_doc_name(const char *name)
{
    return doc_ext_len(name) > 0;
}

// Strip the extension (in place)
static void strip_doc_ext(char *name)
{
    size_t e = doc_ext_len(name);
    if (e)
        name[strlen(name) - e] = 0;
}

// Book title from the path: file name without extension, shortened if needed
static void book_title(struct app *a, char *out, size_t len, float size, float maxw)
{
    const char *name = strrchr(a->path, '/');
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s", name ? name + 1 : a->path);
    size_t n = strlen(tmp);
    (void)n;
    strip_doc_ext(tmp);
    fit_text(a, tmp, out, len, size, maxw);
}

/* ===================================================================== */
/*  Audio: MP3/WAV/OGG via the MediaTek audio driver /dev/eac           */
/* ===================================================================== */
//
// Without Android there is no ALSA device: the kernel only offers /dev/eac, which
// writes registers of the audio block (AFE) in the MT8127 and of the codec in the
// MT6323 PMIC, allocates a buffer in audio SRAM and accepts samples via write().
// The register sequences are taken from Android's audio.primary.mt8127.so.
//
// A separate thread decodes and writes; the UI only sends commands
// (play, pause, seek, stop) and reads the state.

#include <pthread.h>

#define VOL_FILE   "/data/pixi-volume.txt"
#define H2W_STATE  "/sys/class/switch/h2w/state"

typedef struct { uint32_t offset, value, mask; } eac_reg;
#define EAC_M 'C'
#define EAC_SET_AFE     _IOWR(EAC_M, 0x00, eac_reg *)
#define EAC_GET_AFE     _IOWR(EAC_M, 0x01, eac_reg *)
#define EAC_SET_ANA     _IOWR(EAC_M, 0x02, eac_reg *)
#define EAC_GET_ANA     _IOWR(EAC_M, 0x03, eac_reg *)
#define EAC_ALLOC_DL1   _IOWR(EAC_M, 0x10, unsigned int)
#define EAC_FREE_DL1    _IOWR(EAC_M, 0x11, unsigned int)
#define EAC_START_MEMIF _IOWR(EAC_M, 0x20, unsigned int)
#define EAC_STBY_MEMIF  _IOWR(EAC_M, 0x21, unsigned int)
#define EAC_CLOCK       _IOWR(EAC_M, 0x51, int)
#define EAC_26M_CLOCK   _IOWR(EAC_M, 0x52, int)
#define EAC_ANA_CLOCK   _IOWR(EAC_M, 0x55, int)
#define EAC_SPK_ON      _IOW(EAC_M, 0xa1, int)
#define EAC_SPK_OFF     _IOW(EAC_M, 0xa2, int)
#define EAC_MEM_DL1     0
#define EAC_BUF         0x4000
#define AU_CHUNK        1024

// Sample rates the DAC supports directly, with their register values
static const struct au_rate { int hz, afe, newif; uint32_t src2; } au_rates[] = {
    {  8000, 0, 0, 0x03001822 }, { 11025, 1, 1, 0x13001802 }, { 12000, 2, 2, 0x23001802 },
    { 16000, 4, 3, 0x33001822 }, { 22050, 5, 4, 0x43001802 }, { 24000, 6, 5, 0x53001802 },
    { 32000, 8, 6, 0x63001802 }, { 44100, 9, 7, 0x73001802 }, { 48000, 10, 8, 0x83001802 },
};

enum { A_STOP, A_PLAY, A_PAUSE };
enum { AC_NONE, AC_PLAY, AC_LOAD, AC_TOGGLE, AC_STOP, AC_SEEK };
enum { OUT_NONE, OUT_HP, OUT_SPK };

static struct {
    pthread_mutex_t m;
    pthread_cond_t c;
    struct { int cmd; long ms; char path[512]; } q[8];
    int qn;
    int idle;
    // State (read under m)
    int state;
    char path[512];
    long pos_ms, len_ms;
    int ended;
    int failed;
    int out;
    int volume;
} au = { .m = PTHREAD_MUTEX_INITIALIZER, .c = PTHREAD_COND_INITIALIZER, .volume = 60 };

static int has_ext(const char *name, const char *const *ext, int n)
{
    const char *dot = strrchr(name, '.');
    if (!dot)
        return 0;
    for (int i = 0; i < n; i++)
        if (strcasecmp(dot, ext[i]) == 0)
            return 1;
    return 0;
}

static const char *const audio_exts[] = { ".mp3", ".wav", ".ogg", ".m4a", ".aac", ".flac", ".opus" };
static const char *const video_exts[] = { ".mp4", ".m4v", ".mkv", ".avi", ".mov", ".ts", ".mpg", ".mpeg", ".flv" };

static int is_audio_name(const char *name)
{
    return has_ext(name, audio_exts, sizeof audio_exts / sizeof audio_exts[0]);
}

static int is_video_name(const char *name)
{
    return has_ext(name, video_exts, sizeof video_exts / sizeof video_exts[0]);
}

/* ---------- Decoders ---------- */

struct au_dec {
    int type;
    mp3dec_ex_t mp3;
    drwav wav;
    stb_vorbis *ogg;
    int rate, ch;
    uint64_t total, pos;
    // FFmpeg (M4A/AAC/FLAC/Opus and the audio track of videos)
    AVFormatContext *fmt;
    AVCodecContext *cc;
    SwrContext *swr;
    AVPacket *pkt;
    AVFrame *frm;
    int ast, eof;
    int16_t *pend;
    int pend_n, pend_off, pend_cap;
    int64_t skip_until;
};

static void ff_close(struct au_dec *d)
{
    av_packet_free(&d->pkt);
    av_frame_free(&d->frm);
    swr_free(&d->swr);
    avcodec_free_context(&d->cc);
    avformat_close_input(&d->fmt);
    free(d->pend);
    d->pend = NULL;
}

static int ff_rate_ok(int hz);

// Open the audio track via FFmpeg; video without sound: silence of video length (clock for the picture)
static int ff_open(struct au_dec *d, const char *path)
{
    if (avformat_open_input(&d->fmt, path, NULL, NULL) < 0)
        return 0;
    if (avformat_find_stream_info(d->fmt, NULL) < 0)
        goto fail;
    d->ast = av_find_best_stream(d->fmt, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
    long long dur = d->fmt->duration > 0 ? d->fmt->duration : 0;
    if (d->ast < 0) {
        if (!is_video_name(path))
            goto fail;
        avformat_close_input(&d->fmt);
        d->type = 5;
        d->rate = 48000;
        d->ch = 2;
        d->total = (uint64_t)(dur * 48 / 1000);
        return d->total > 0;
    }
    for (unsigned i = 0; i < d->fmt->nb_streams; i++)
        d->fmt->streams[i]->discard = (int)i == d->ast ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
    AVStream *st = d->fmt->streams[d->ast];
    const AVCodec *c = avcodec_find_decoder(st->codecpar->codec_id);
    if (!c || !(d->cc = avcodec_alloc_context3(c)) ||
        avcodec_parameters_to_context(d->cc, st->codecpar) < 0 || avcodec_open2(d->cc, c, NULL) < 0)
        goto fail;
    d->rate = ff_rate_ok(d->cc->sample_rate) ? d->cc->sample_rate : 48000;
    d->ch = 2;
    AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    if (swr_alloc_set_opts2(&d->swr, &stereo, AV_SAMPLE_FMT_S16, d->rate,
                            &d->cc->ch_layout, d->cc->sample_fmt, d->cc->sample_rate, 0, NULL) < 0 ||
        swr_init(d->swr) < 0)
        goto fail;
    d->pkt = av_packet_alloc();
    d->frm = av_frame_alloc();
    if (st->duration > 0)
        dur = av_rescale_q(st->duration, st->time_base, (AVRational){ 1, 1000000 });
    d->total = (uint64_t)(dur * d->rate / 1000000);
    d->type = 4;
    d->skip_until = -1;
    return 1;
fail:
    ff_close(d);
    return 0;
}

// Fetch the next decoded frames into pend; 0 = end
static int ff_fill(struct au_dec *d)
{
    for (;;) {
        int r = avcodec_receive_frame(d->cc, d->frm);
        if (r == 0) {
            int max = swr_get_out_samples(d->swr, d->frm->nb_samples);
            if (max > d->pend_cap) {
                d->pend_cap = max + 1024;
                d->pend = realloc(d->pend, (size_t)d->pend_cap * 4);
            }
            uint8_t *o = (uint8_t *)d->pend;
            int got = swr_convert(d->swr, &o, max, (const uint8_t **)d->frm->extended_data, d->frm->nb_samples);
            int64_t pts = d->frm->best_effort_timestamp;
            av_frame_unref(d->frm);
            if (got <= 0)
                continue;
            d->pend_n = got;
            d->pend_off = 0;
            if (d->skip_until >= 0 && pts != AV_NOPTS_VALUE) {
                AVStream *st = d->fmt->streams[d->ast];
                int64_t f0 = av_rescale_q(pts, st->time_base, (AVRational){ 1, d->rate });
                if (f0 + got <= d->skip_until)
                    continue;
                if (f0 < d->skip_until)
                    d->pend_off = (int)(d->skip_until - f0);
                d->skip_until = -1;
            }
            return 1;
        }
        if (r == AVERROR_EOF)
            return 0;
        if (d->eof) {
            avcodec_send_packet(d->cc, NULL);
            continue;
        }
        if (av_read_frame(d->fmt, d->pkt) < 0) {
            d->eof = 1;
            continue;
        }
        if (d->pkt->stream_index == d->ast)
            avcodec_send_packet(d->cc, d->pkt);
        av_packet_unref(d->pkt);
    }
}

static int ff_read(struct au_dec *d, int16_t *out, int n)
{
    int got = 0;
    while (got < n) {
        if (d->pend_off >= d->pend_n && !ff_fill(d))
            break;
        int k = d->pend_n - d->pend_off;
        if (k > n - got) k = n - got;
        memcpy(out + 2 * got, d->pend + 2 * d->pend_off, (size_t)k * 4);
        d->pend_off += k;
        got += k;
    }
    return got;
}

static void ff_seek(struct au_dec *d, uint64_t frame)
{
    AVStream *st = d->fmt->streams[d->ast];
    int64_t ts = av_rescale_q((int64_t)frame, (AVRational){ 1, d->rate }, st->time_base);
    if (st->start_time != AV_NOPTS_VALUE)
        ts += st->start_time;
    av_seek_frame(d->fmt, d->ast, ts, AVSEEK_FLAG_BACKWARD);
    avcodec_flush_buffers(d->cc);
    d->pend_n = d->pend_off = 0;
    d->eof = 0;
    d->skip_until = (int64_t)frame + (st->start_time != AV_NOPTS_VALUE ?
                    av_rescale_q(st->start_time, st->time_base, (AVRational){ 1, d->rate }) : 0);
}

static int dec_open_own(struct au_dec *d, const char *path, size_t n);

static int dec_open(struct au_dec *d, const char *path)
{
    memset(d, 0, sizeof *d);
    size_t n = strlen(path);
    int own = n > 4 && (strcasecmp(path + n - 4, ".mp3") == 0 || strcasecmp(path + n - 4, ".wav") == 0 ||
                        strcasecmp(path + n - 4, ".ogg") == 0);
    if (!own || (dec_open_own(d, path, n) == 0 && (memset(d, 0, sizeof *d), 1)))
        return ff_open(d, path);
    return 1;
}

static int dec_open_own(struct au_dec *d, const char *path, size_t n)
{
    if (n > 4 && strcasecmp(path + n - 4, ".mp3") == 0) {
        if (mp3dec_ex_open(&d->mp3, path, MP3D_SEEK_TO_SAMPLE) || !d->mp3.info.hz || !d->mp3.info.channels)
            return 0;
        d->type = 1;
        d->rate = d->mp3.info.hz;
        d->ch = d->mp3.info.channels;
        d->total = d->mp3.samples / d->ch;
    } else if (n > 4 && strcasecmp(path + n - 4, ".wav") == 0) {
        if (!drwav_init_file(&d->wav, path, NULL))
            return 0;
        d->type = 2;
        d->rate = d->wav.sampleRate;
        d->ch = d->wav.channels;
        d->total = d->wav.totalPCMFrameCount;
    } else {
        int err = 0;
        d->ogg = stb_vorbis_open_filename(path, &err, NULL);
        if (!d->ogg)
            return 0;
        stb_vorbis_info inf = stb_vorbis_get_info(d->ogg);
        d->type = 3;
        d->rate = inf.sample_rate;
        d->ch = inf.channels;
        d->total = stb_vorbis_stream_length_in_samples(d->ogg);
    }
    if (d->rate <= 0 || d->ch <= 0) {
        d->type = 0;
        return 0;
    }
    return 1;
}

// Up to n frames as 16-bit stereo into out; returns the frames read (0 = end)
static int dec_read(struct au_dec *d, int16_t *out, int n)
{
    static int16_t tmp[AU_CHUNK * 8];
    if (n > AU_CHUNK) n = AU_CHUNK;
    int ch = d->ch > 8 ? 8 : d->ch, got = 0;
    if (d->type == 1)
        got = (int)(mp3dec_ex_read(&d->mp3, tmp, (size_t)n * d->ch) / d->ch);
    else if (d->type == 2)
        got = (int)drwav_read_pcm_frames_s16(&d->wav, n, tmp);
    else if (d->type == 3)
        got = stb_vorbis_get_samples_short_interleaved(d->ogg, ch, tmp, n * ch);
    else if (d->type == 4) {
        got = ff_read(d, out, n);
        d->pos += got;
        return got;
    } else if (d->type == 5) {
        got = d->pos + n > d->total ? (int)(d->total - d->pos) : n;
        memset(out, 0, (size_t)(got > 0 ? got : 0) * 4);
        d->pos += got > 0 ? got : 0;
        return got > 0 ? got : 0;
    }
    if (got <= 0)
        return 0;
    for (int i = 0; i < got; i++) {
        out[2 * i] = tmp[i * ch];
        out[2 * i + 1] = tmp[i * ch + (ch > 1)];
    }
    d->pos += got;
    return got;
}

static void dec_seek(struct au_dec *d, uint64_t frame)
{
    if (d->total && frame >= d->total)
        frame = d->total - 1;
    if (d->type == 1)
        mp3dec_ex_seek(&d->mp3, frame * d->ch);
    else if (d->type == 2)
        drwav_seek_to_pcm_frame(&d->wav, frame);
    else if (d->type == 3)
        stb_vorbis_seek(d->ogg, (unsigned)frame);
    else if (d->type == 4)
        ff_seek(d, frame);
    d->pos = frame;
}

static void dec_close(struct au_dec *d)
{
    if (d->type == 1)
        mp3dec_ex_close(&d->mp3);
    else if (d->type == 2)
        drwav_uninit(&d->wav);
    else if (d->type == 3)
        stb_vorbis_close(d->ogg);
    else if (d->type == 4)
        ff_close(d);
    d->type = 0;
}

/* ---------- Hardware ---------- */

static int hw_fd = -1;
static int hw_rate, hw_out;

static void afe_w(uint32_t o, uint32_t v, uint32_t m) { eac_reg r = { o, v, m }; ioctl(hw_fd, EAC_SET_AFE, &r); }
static void ana_w(uint32_t o, uint32_t v, uint32_t m) { eac_reg r = { o, v, m }; ioctl(hw_fd, EAC_SET_ANA, &r); }
static uint32_t ana_r(uint32_t o) { eac_reg r = { o, 0, 0xffff }; ioctl(hw_fd, EAC_GET_ANA, &r); return r.value; }

// Small debug log: /data/pixi-audio.log (readable via TWRP)
#ifndef AU_LOG
#define AU_LOG "/data/pixi-audio.log"
#endif
static void au_log(const char *fmt, ...)
{
    static int lines;
    FILE *f = fopen(AU_LOG, lines++ ? "a" : "w");
    if (!f)
        return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

// Without devtmpfs (the stock kernel has none) nobody creates /dev/eac:
// read its number from /sys/class/misc/eac/dev and create the node here
static void eac_node(void)
{
    if (access("/dev/eac", F_OK) == 0)
        return;
    char b[32] = "";
    FILE *f = fopen("/sys/class/misc/eac/dev", "r");
    if (!f) {
        au_log("kein /sys/class/misc/eac/dev");
        return;
    }
    if (!fgets(b, sizeof b, f)) b[0] = 0;
    fclose(f);
    unsigned ma = 0, mi = 0;
    if (sscanf(b, "%u:%u", &ma, &mi) == 2) {
        int r = mknod("/dev/eac", S_IFCHR | 0600, makedev(ma, mi));
        au_log("mknod /dev/eac %u:%u -> %d", ma, mi, r);
    }
}

static const struct au_rate *rate_info(int hz)
{
    for (unsigned i = 0; i < sizeof au_rates / sizeof au_rates[0]; i++)
        if (au_rates[i].hz == hz)
            return &au_rates[i];
    return NULL;
}

static int ff_rate_ok(int hz)
{
    return rate_info(hz) != NULL;
}

// Amplifier: headphones or speaker on, the other one off
static void hw_amp_off(void)
{
    if (hw_out == OUT_SPK) {
        ioctl(hw_fd, EAC_SPK_OFF, 0);
        ana_w(0x0052, 0x0000, 0xffff);
        ana_w(0x006a, 0x0000, 0xffff);
        ana_w(0x010a, 0x000e, 0x000e);
        ana_w(0x070e, 0x2500, 0xffff);
        ana_w(0x070e, 0x2400, 0xffff);
    } else if (hw_out == OUT_HP) {
        ana_w(0x070a, 0x0014, 0xffff);
    }
    if (hw_out != OUT_NONE) {
        ana_w(0x070c, 0xf7f2, 0xffff);
        ana_w(0x0708, 0x0000, 0xffff);
        ana_w(0x0700, 0x0000, 0x1000);
        ana_w(0x070c, 0x37e2, 0xffff);
    }
    hw_out = OUT_NONE;
}

static void hw_amp(int out)
{
    if (hw_fd < 0 || out == hw_out)
        return;
    hw_amp_off();
    if (out == OUT_HP) {
        ana_w(0x070c, 0xf7f2, 0xffff);
        ana_w(0x0700, 0x7000, 0xf000);
        ana_w(0x070a, 0x0014, 0xffff);
        ana_w(0x0708, 0x007c, 0xffff);
        usleep(10000);
        ana_w(0x070c, 0xf5ba, 0xffff);
        ana_w(0x070a, 0x2214, 0xffff);
    } else {
        ana_w(0x070e, 0x2400, 0xffff);
        ana_w(0x070c, 0xb7f6, 0xffff);
        ana_w(0x0700, 0x7000, 0xf000);
        ana_w(0x0708, 0x0014, 0xffff);
        usleep(10000);
        ana_w(0x070e, 0x35b0, 0xffff);
        ana_w(0x010c, 0x000e, 0x000e);
        ana_w(0x0056, 0x0214, 0xffff);
        ana_w(0x0064, 0x0400, 0xffff);
        ana_w(0x0052, 0x3008, 0xffff);
        ana_w(0x0052, 0x3009, 0xffff);
        usleep(5000);
        ana_w(0x0052, 0x3000, 0xffff);
        ana_w(0x0052, 0x3005, 0xffff);
        ana_w(0x006a, 0x0a00, 0xffff);
        ioctl(hw_fd, EAC_SPK_ON, 0);
    }
    hw_out = out;
}

static void hw_close(void)
{
    if (hw_fd == -2)
        hw_fd = -1;
    if (hw_fd < 0)
        return;
    hw_amp_off();
    ana_w(0x4000, 0, 0x3);
    ana_w(0x010a, 0x100, 0x100);
    afe_w(0x010, 0, 0x2);
    afe_w(0x3a0, 0, 1);
    afe_w(0x124, 0, 1);
    afe_w(0x034, 0, 1);
    afe_w(0x108, 0, 1);
    ioctl(hw_fd, EAC_STBY_MEMIF, EAC_MEM_DL1);
    ioctl(hw_fd, EAC_FREE_DL1, 0);
    ioctl(hw_fd, EAC_ANA_CLOCK, 0);
    ioctl(hw_fd, EAC_26M_CLOCK, 0);
    ioctl(hw_fd, EAC_CLOCK, 0);
    close(hw_fd);
    hw_fd = -1;
    hw_rate = 0;
}

static int hw_open(int hz)
{
    const struct au_rate *r = rate_info(hz);
    if (!r)
        return 0;
    if (hw_fd >= 0 && hw_rate == hz)
        return 1;
    hw_close();
    eac_node();
    hw_fd = open("/dev/eac", O_RDWR | O_CLOEXEC);
    au_log("hw_open %d Hz: fd=%d (%s)", hz, hw_fd, hw_fd < 0 ? strerror(errno) : "ok");
    if (hw_fd < 0) {
        hw_fd = -2;
        hw_rate = hz;
        return 1;
    }
    hw_rate = hz;
    ioctl(hw_fd, EAC_CLOCK, 1);
    ioctl(hw_fd, EAC_26M_CLOCK, 1);
    ioctl(hw_fd, EAC_ANA_CLOCK, 1);
    ioctl(hw_fd, EAC_ALLOC_DL1, EAC_BUF);
    ioctl(hw_fd, EAC_START_MEMIF, EAC_MEM_DL1);
    afe_w(0x014, r->afe, 0xf);
    afe_w(0x014, 0, 1u << 21);
    afe_w(0x024, 1u << 21, 1u << 21);
    afe_w(0x028, 1u << 6, 1u << 6);
    afe_w(0x3a0, r->afe << 4, 0xf0);
    afe_w(0x3ac, AU_CHUNK, 0xffffffff);
    afe_w(0x3a0, 1, 1);
    static int16_t zero[AU_CHUNK * 2];
    if (write(hw_fd, zero, sizeof zero) < 0) {}
    ana_w(0x010c, 0x100, 0x100);
    ana_w(0x4024, (r->newif << 12) | 0x330, 0xffff);
    ana_w(0x4002, r->afe, 0xf);
    ana_w(0x4016, ((ana_r(0x4016) & 1) ^ 1) << 8, 0x100);
    ana_w(0x4000, 1, 1);
    afe_w(0x260, 0, 0xffffffff);
    afe_w(0x264, 0, 0xffffffff);
    afe_w(0x108, r->src2, 0xffffffff);
    afe_w(0x10c, 0xf74f0000, 0xffffffff);
    afe_w(0x034, (r->afe << 8) | (1 << 3), 0xffffffff);
    afe_w(0x108, 1, 1);
    afe_w(0x034, 1, 1);
    afe_w(0x124, 1, 1);
    afe_w(0x4c4, 0, 0x10);
    afe_w(0x010, 0x3, 0x3);
    return 1;
}

static void hw_write(const int16_t *buf, int frames)
{
    if (hw_fd == -2) {
#ifdef AU_TEST_CAPTURE
        AU_TEST_CAPTURE(buf, frames, hw_rate);
#endif
        usleep((useconds_t)((long long)frames * 1000000 / hw_rate));
        return;
    }
    if (hw_fd >= 0 && write(hw_fd, buf, (size_t)frames * 4) < 0)
        usleep(20000);
}

static int headphones_in(void)
{
    char b[8] = "";
    int fd = open(H2W_STATE, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    ssize_t n = read(fd, b, sizeof b - 1);
    close(fd);
    return n > 0 && atoi(b) > 0;
}

/* ---------- Playback thread ---------- */

static long au_now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000L + t.tv_nsec / 1000000;
}

static void *audio_thread(void *arg)
{
    (void)arg;
    static struct au_dec d;
    static int16_t buf[AU_CHUNK * 2], out[AU_CHUNK * 2];
    int open_dec = 0;
    long paused_at = 0, hp_checked = 0;
    // Resample to 48 kHz for rates the DAC cannot do directly (e.g. 96 kHz)
    uint32_t step = 1 << 16, frac = 0;
    int16_t prev[2] = { 0, 0 };
    int have = 0, idx = 0;

    for (;;) {
        pthread_mutex_lock(&au.m);
        while (au.qn == 0 && au.state != A_PLAY) {
            if (au.state == A_PAUSE && hw_fd != -1 && au_now_ms() - paused_at > 15000) {
                pthread_mutex_unlock(&au.m);
                hw_close();
                pthread_mutex_lock(&au.m);
                continue;
            }
            au.idle = 1;
            pthread_cond_broadcast(&au.c);
            struct timespec t;
            clock_gettime(CLOCK_REALTIME, &t);
            t.tv_sec += 1;
            pthread_cond_timedwait(&au.c, &au.m, &t);
        }
        au.idle = 0;
        int cmd = AC_NONE;
        char path[512] = "";
        long ms = 0;
        if (au.qn > 0) {
            cmd = au.q[0].cmd;
            ms = au.q[0].ms;
            snprintf(path, sizeof path, "%s", au.q[0].path);
            memmove(&au.q[0], &au.q[1], sizeof au.q[0] * (au.qn - 1));
            au.qn--;
        }
        int vol = au.volume;
        pthread_mutex_unlock(&au.m);

        if (cmd == AC_PLAY || cmd == AC_LOAD) {
            if (open_dec)
                dec_close(&d);
            open_dec = dec_open(&d, path);
            au_log("play %s ab %ld ms: %s, %d Hz, %d Kanäle, %llu Frames", path, ms,
                   open_dec ? "ok" : "FEHLER", d.rate, d.ch, (unsigned long long)d.total);
            pthread_mutex_lock(&au.m);
            snprintf(au.path, sizeof au.path, "%s", path);
            au.ended = 0;
            au.failed = !open_dec;
            if (!open_dec)
                au.state = A_STOP;
            au.len_ms = open_dec ? (long)(d.total * 1000 / d.rate) : 0;
            au.pos_ms = 0;
            pthread_mutex_unlock(&au.m);
            if (!open_dec) {
                hw_close();
                continue;
            }
            int hz = rate_info(d.rate) ? d.rate : 48000;
            step = (uint32_t)(((uint64_t)d.rate << 16) / hz);
            frac = 0;
            have = idx = 0;
            if (ms > 0 && d.total)
                dec_seek(&d, (uint64_t)ms * d.rate / 1000);
            pthread_mutex_lock(&au.m);
            au.pos_ms = (long)(d.pos * 1000 / d.rate);
            pthread_mutex_unlock(&au.m);
            if (cmd == AC_LOAD) {
                hw_close();
                paused_at = au_now_ms();
                continue;
            }
            if (d.type == 5) {
                hw_close();
                hw_fd = -2;
                hw_rate = 48000;
            } else if (!hw_open(hz)) {
                pthread_mutex_lock(&au.m);
                au.state = A_STOP;
                au.failed = 1;
                pthread_mutex_unlock(&au.m);
                continue;
            }
            hp_checked = 0;
        } else if (cmd == AC_TOGGLE) {
            pthread_mutex_lock(&au.m);
            if (au.state == A_PLAY && !open_dec)
                au.state = A_STOP;
            if (au.state == A_PAUSE)
                paused_at = au_now_ms();
            int st = au.state;
            pthread_mutex_unlock(&au.m);
            au_log("toggle -> %s", st == A_PLAY ? "spielt" : st == A_PAUSE ? "Pause" : "stopp");
            if (st == A_PLAY && hw_fd == -1) {
                if (d.type == 5) {
                    hw_fd = -2;
                    hw_rate = 48000;
                } else {
                    hw_open(rate_info(d.rate) ? d.rate : 48000);
                }
                hp_checked = 0;
            }
        } else if (cmd == AC_STOP) {
            if (open_dec)
                dec_close(&d);
            open_dec = 0;
            hw_close();
            pthread_mutex_lock(&au.m);
            au.state = A_STOP;
            au.path[0] = 0;
            au.pos_ms = au.len_ms = 0;
            pthread_mutex_unlock(&au.m);
            continue;
        } else if (cmd == AC_SEEK && open_dec) {
            dec_seek(&d, (uint64_t)(ms < 0 ? 0 : ms) * d.rate / 1000);
            have = idx = 0;
            pthread_mutex_lock(&au.m);
            au.pos_ms = (long)(d.pos * 1000 / d.rate);
            pthread_mutex_unlock(&au.m);
        }

        pthread_mutex_lock(&au.m);
        int playing = au.state == A_PLAY;
        pthread_mutex_unlock(&au.m);
        if (!playing || !open_dec)
            continue;

        // Headphones plugged in/out? (every 0.5 s)
        if (au_now_ms() - hp_checked > 500) {
            hp_checked = au_now_ms();
            int o = headphones_in() ? OUT_HP : OUT_SPK;
            if (o != hw_out && hw_fd >= 0)
                hw_amp(o);
            pthread_mutex_lock(&au.m);
            au.out = o;
            pthread_mutex_unlock(&au.m);
        }

        // Decode one block (resampled to 48 kHz if needed) and output it
        int n = 0, end = 0;
        if (step == 1 << 16) {
            n = dec_read(&d, out, AU_CHUNK);
            end = n == 0;
        } else {
            while (n < AU_CHUNK) {
                while (frac >= 1 << 16) {
                    if (idx >= have) {
                        have = dec_read(&d, buf, AU_CHUNK);
                        idx = 0;
                        if (have <= 0) { end = 1; break; }
                    }
                    prev[0] = buf[2 * idx];
                    prev[1] = buf[2 * idx + 1];
                    idx++;
                    frac -= 1 << 16;
                }
                if (end)
                    break;
                int16_t nx0 = idx < have ? buf[2 * idx] : prev[0], nx1 = idx < have ? buf[2 * idx + 1] : prev[1];
                out[2 * n] = (int16_t)(prev[0] + (((nx0 - prev[0]) * (int32_t)(frac >> 1)) >> 15));
                out[2 * n + 1] = (int16_t)(prev[1] + (((nx1 - prev[1]) * (int32_t)(frac >> 1)) >> 15));
                frac += step;
                n++;
            }
        }
        if (n > 0) {
            int g = vol * vol * 65536 / 10000;
            for (int i = 0; i < 2 * n; i++)
                out[i] = (int16_t)((out[i] * g) >> 16);
            hw_write(out, n);
        }
        pthread_mutex_lock(&au.m);
        au.pos_ms = (long)(d.pos * 1000 / d.rate);
        if (end) {
            au.state = A_STOP;
            au.ended = 1;
            au.pos_ms = au.len_ms;
        }
        pthread_mutex_unlock(&au.m);
        if (end) {
            au_log("Ende bei %llu von %llu Frames", (unsigned long long)d.pos, (unsigned long long)d.total);
            dec_close(&d);
            open_dec = 0;
            static int16_t zero[AU_CHUNK * 2];
            hw_write(zero, AU_CHUNK);
            hw_close();
        }
    }
    return NULL;
}

/* ---------- Interface for the UI ---------- */

static int audio_started;

static void audio_init(void)
{
    char b[16] = "";
    FILE *f = fopen(VOL_FILE, "r");
    if (f) {
        if (fgets(b, sizeof b, f))
            au.volume = atoi(b);
        fclose(f);
    }
    if (au.volume < 0 || au.volume > 100)
        au.volume = 60;
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &at, audio_thread, NULL) == 0) {
        audio_started = 1;
        struct sched_param sp = { .sched_priority = 10 };
        pthread_setschedparam(t, SCHED_FIFO, &sp);
    }
    pthread_attr_destroy(&at);
}

static void audio_cmd(int cmd, const char *path, long ms)
{
    if (!audio_started)
        return;
    pthread_mutex_lock(&au.m);
    if (au.qn == (int)(sizeof au.q / sizeof au.q[0])) {
        memmove(&au.q[0], &au.q[1], sizeof au.q[0] * (au.qn - 1));
        au.qn--;
    }
    au.q[au.qn].cmd = cmd;
    au.q[au.qn].ms = ms;
    snprintf(au.q[au.qn].path, sizeof au.q[0].path, "%s", path ? path : "");
    au.qn++;
    if (cmd == AC_PLAY || cmd == AC_LOAD) {
        snprintf(au.path, sizeof au.path, "%s", path);
        au.state = cmd == AC_PLAY ? A_PLAY : A_PAUSE;
        au.pos_ms = ms;
        au.ended = au.failed = 0;
    } else if (cmd == AC_SEEK) {
        au.pos_ms = ms;
    } else if (cmd == AC_TOGGLE) {
        if (au.state == A_PLAY)
            au.state = A_PAUSE;
        else if (au.state == A_PAUSE)
            au.state = A_PLAY;
    }
    pthread_cond_broadcast(&au.c);
    pthread_mutex_unlock(&au.m);
}

// Wait until the thread has finished the command (for power-off)
static void audio_stop_wait(void)
{
    if (!audio_started)
        return;
    audio_cmd(AC_STOP, NULL, 0);
    pthread_mutex_lock(&au.m);
    for (int i = 0; i < 30 && !(au.idle && au.qn == 0); i++) {
        struct timespec t;
        clock_gettime(CLOCK_REALTIME, &t);
        t.tv_nsec += 100 * 1000000;
        if (t.tv_nsec >= 1000000000) { t.tv_sec++; t.tv_nsec -= 1000000000; }
        pthread_cond_timedwait(&au.c, &au.m, &t);
    }
    pthread_mutex_unlock(&au.m);
}

struct au_status { int state, ended, failed, out, volume; long pos_ms, len_ms; char path[512]; };

static void audio_status(struct au_status *s)
{
    pthread_mutex_lock(&au.m);
    s->state = au.state;
    s->ended = au.ended;
    s->failed = au.failed;
    s->out = au.out;
    s->volume = au.volume;
    s->pos_ms = au.pos_ms;
    s->len_ms = au.len_ms;
    snprintf(s->path, sizeof s->path, "%s", au.path);
    pthread_mutex_unlock(&au.m);
}

static void audio_set_volume(int v)
{
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    pthread_mutex_lock(&au.m);
    au.volume = v;
    pthread_mutex_unlock(&au.m);
}

static void audio_clear_flags(void)
{
    pthread_mutex_lock(&au.m);
    au.ended = au.failed = 0;
    pthread_mutex_unlock(&au.m);
}

/* ===================================================================== */
/*  Video: FFmpeg decodes, the picture follows the audio clock          */
/* ===================================================================== */
//
// The audio engine plays the sound (audio track via FFmpeg, see ff_open); its
// playback position is the clock. A separate thread reads only the video stream,
// decodes it (FFmpeg uses all 4 cores) and holds each frame until the clock gets
// there; late frames are skipped. The finished frame (scaled, rotated in landscape)
// goes into one of two framebuffer-sized buffers; the main thread copies it to the
// screen and draws the controls on top.

enum { VC_NONE, VC_OPEN, VC_STOP, VC_SEEK, VC_GEOM };

static struct {
    pthread_mutex_t m;
    pthread_cond_t c;
    int cmd;
    char cmd_path[512];
    long cmd_ms;
    int pipe_r, pipe_w;
    // Display (set by the main thread)
    int W, H, rot;
    int red_first;
    uint32_t *buf[2];
    int front;
    int have_frame;
    // State
    int open;
    int vw, vh;
    long shown, dropped;
} vid = { .m = PTHREAD_MUTEX_INITIALIZER, .c = PTHREAD_COND_INITIALIZER, .pipe_r = -1, .pipe_w = -1 };

// Audio clock in ms (what is audible now: decode position minus the audio SRAM buffer)
static long audio_clock_ms(int *playing)
{
    pthread_mutex_lock(&au.m);
    long p = au.pos_ms;
    *playing = au.state == A_PLAY;
    pthread_mutex_unlock(&au.m);
    if (hw_fd >= 0 && hw_rate > 0)
        p -= (long)(EAC_BUF / 4) * 1000 / hw_rate;
    return p < 0 ? 0 : p;
}

static void vid_cmd(int cmd, const char *path, long ms)
{
    pthread_mutex_lock(&vid.m);
    if (vid.cmd == VC_OPEN && cmd == VC_SEEK) {
        vid.cmd_ms = ms;
    } else if (!(vid.cmd == VC_OPEN && cmd == VC_GEOM)) {
        vid.cmd = cmd;
        vid.cmd_ms = ms;
        if (path)
            snprintf(vid.cmd_path, sizeof vid.cmd_path, "%s", path);
    }
    pthread_cond_broadcast(&vid.c);
    pthread_mutex_unlock(&vid.m);
}

// Draw the frame into the free buffer: fit (keep aspect ratio), black borders
static void vid_present(struct SwsContext **sws, AVFrame *f, uint32_t *tmp)
{
    int W = vid.W, H = vid.H, rot = vid.rot;
    int LW = rot ? H : W, LH = rot ? W : H;
    double sar = f->sample_aspect_ratio.num > 0 ? av_q2d(f->sample_aspect_ratio) : 1.0;
    double ar = f->width * sar / f->height;
    int dw = LW, dh = (int)(LW / ar + 0.5);
    if (dh > LH) {
        dh = LH;
        dw = (int)(LH * ar + 0.5);
    }
    dw &= ~1;
    dh &= ~1;
    int ox = (LW - dw) / 2, oy = (LH - dh) / 2;
    int back = !vid.front;
    uint32_t *dst = vid.buf[back];
    *sws = sws_getCachedContext(*sws, f->width, f->height, f->format, dw, dh,
                                vid.red_first ? AV_PIX_FMT_RGBA : AV_PIX_FMT_BGRA,
                                SWS_FAST_BILINEAR, NULL, NULL, NULL);
    if (!*sws)
        return;
    static long geom[2] = { -1, -1 };
    long key = ((long)rot << 30) ^ ((long)ox << 20) ^ ((long)oy << 10) ^ dw ^ ((long)dh << 15);
    if (geom[back] != key) {
        for (size_t i = 0; i < (size_t)W * H; i++)
            dst[i] = 0xFF000000u;
        geom[back] = key;
    }
    if (!rot) {
        uint8_t *d[1] = { (uint8_t *)(dst + (size_t)oy * W + ox) };
        int ls[1] = { W * 4 };
        sws_scale(*sws, (const uint8_t *const *)f->data, f->linesize, 0, f->height, d, ls);
    } else {
        // logical (lx, ly) -> physical (W-1-ly, lx): scale first, then rotate in tiles
        uint8_t *d[1] = { (uint8_t *)tmp };
        int ls[1] = { dw * 4 };
        sws_scale(*sws, (const uint8_t *const *)f->data, f->linesize, 0, f->height, d, ls);
        for (int ty = 0; ty < dh; ty += 16)
            for (int tx = 0; tx < dw; tx += 16) {
                int ey = ty + 16 < dh ? ty + 16 : dh, ex = tx + 16 < dw ? tx + 16 : dw;
                for (int y = ty; y < ey; y++) {
                    const uint32_t *srow = tmp + (size_t)y * dw;
                    int px = W - 1 - (oy + y);
                    for (int x = tx; x < ex; x++)
                        dst[(size_t)(ox + x) * W + px] = srow[x];
                }
            }
    }
    pthread_mutex_lock(&vid.m);
    vid.front = back;
    vid.have_frame = 1;
    pthread_mutex_unlock(&vid.m);
    char b = 1;
    if (write(vid.pipe_w, &b, 1) < 0) {}
}

static void *video_thread(void *arg)
{
    (void)arg;
    AVFormatContext *fmt = NULL;
    AVCodecContext *cc = NULL;
    struct SwsContext *sws = NULL;
    AVPacket *pkt = av_packet_alloc();
    AVFrame *f = av_frame_alloc();
    uint32_t *tmp = malloc((size_t)vid.W * vid.H * 4);
    int vst = -1, eof = 0, done = 1;
    long seek_to = -1;
    AVFrame *last = av_frame_alloc();

    for (;;) {
        pthread_mutex_lock(&vid.m);
        while (vid.cmd == VC_NONE && (done || !vid.open)) {
            struct timespec t;
            clock_gettime(CLOCK_REALTIME, &t);
            t.tv_sec += 1;
            pthread_cond_timedwait(&vid.c, &vid.m, &t);
        }
        int cmd = vid.cmd;
        long ms = vid.cmd_ms;
        char path[512];
        snprintf(path, sizeof path, "%s", vid.cmd_path);
        vid.cmd = VC_NONE;
        pthread_mutex_unlock(&vid.m);

        if (cmd == VC_OPEN || cmd == VC_STOP) {
            avcodec_free_context(&cc);
            avformat_close_input(&fmt);
            av_frame_unref(last);
            vid.open = 0;
            done = 1;
            vid.have_frame = 0;
        }
        if (cmd == VC_OPEN) {
            vid.shown = vid.dropped = 0;
            if (avformat_open_input(&fmt, path, NULL, NULL) == 0 && avformat_find_stream_info(fmt, NULL) >= 0 &&
                (vst = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0)) >= 0) {
                for (unsigned i = 0; i < fmt->nb_streams; i++)
                    fmt->streams[i]->discard = (int)i == vst ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
                AVStream *st = fmt->streams[vst];
                const AVCodec *c = avcodec_find_decoder(st->codecpar->codec_id);
                if (c && (cc = avcodec_alloc_context3(c)) && avcodec_parameters_to_context(cc, st->codecpar) >= 0) {
                    cc->thread_count = 4;
                    cc->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
                    if (avcodec_open2(cc, c, NULL) == 0) {
                        vid.open = 1;
                        vid.vw = cc->width;
                        vid.vh = cc->height;
                        done = eof = 0;
                        cmd = VC_SEEK;
                    }
                }
            }
            au_log("video %s: %s %dx%d", path, vid.open ? "ok" : "FEHLER", vid.vw, vid.vh);
            if (!vid.open) {
                avcodec_free_context(&cc);
                avformat_close_input(&fmt);
                continue;
            }
        }
        if (cmd == VC_SEEK && vid.open) {
            AVStream *st = fmt->streams[vst];
            int64_t ts = av_rescale_q(ms, (AVRational){ 1, 1000 }, st->time_base);
            if (st->start_time != AV_NOPTS_VALUE)
                ts += st->start_time;
            av_seek_frame(fmt, vst, ts, AVSEEK_FLAG_BACKWARD);
            avcodec_flush_buffers(cc);
            seek_to = ms;
            eof = 0;
            done = 0;
        }
        if (cmd == VC_GEOM && last->data[0])
            vid_present(&sws, last, tmp);
        if (!vid.open || done)
            continue;

        // Decode one frame
        int r = avcodec_receive_frame(cc, f);
        if (r == AVERROR(EAGAIN)) {
            if (eof) {
                avcodec_send_packet(cc, NULL);
                continue;
            }
            if (av_read_frame(fmt, pkt) < 0) {
                eof = 1;
                continue;
            }
            if (pkt->stream_index == vst)
                avcodec_send_packet(cc, pkt);
            av_packet_unref(pkt);
            continue;
        }
        if (r < 0) {
            done = 1;
            continue;
        }
        AVStream *st = fmt->streams[vst];
        int64_t pts = f->best_effort_timestamp;
        if (pts != AV_NOPTS_VALUE && st->start_time != AV_NOPTS_VALUE)
            pts -= st->start_time;
        long pms = pts == AV_NOPTS_VALUE ? 0 : (long)av_rescale_q(pts, st->time_base, (AVRational){ 1, 1000 });

        if (seek_to >= 0) {
            if (pms + 40 < seek_to) {
                av_frame_unref(f);
                continue;
            }
            seek_to = -1;
            vid_present(&sws, f, tmp);
            av_frame_unref(last);
            av_frame_move_ref(last, f);
            continue;
        }
        // Wait until the audio clock reaches the frame (paused = clock stands still)
        int skip = 0;
        for (;;) {
            int playing;
            long clk = audio_clock_ms(&playing);
            pthread_mutex_lock(&vid.m);
            int pend = vid.cmd != VC_NONE;
            pthread_mutex_unlock(&vid.m);
            if (pend) { skip = 2; break; }
            if (clk >= pms - 8) {
                if (clk - pms > 120) skip = 1;
                break;
            }
            long wait = pms - clk;
            usleep((useconds_t)((playing ? (wait < 20 ? wait : 20) : 30) * 1000));
        }
        if (skip == 2) {
            av_frame_unref(f);
            continue;
        }
        if (skip) {
            vid.dropped++;
            av_frame_unref(f);
            continue;
        }
        vid_present(&sws, f, tmp);
        vid.shown++;
        av_frame_unref(last);
        av_frame_move_ref(last, f);
        if (vid.shown % 250 == 0)
            au_log("video: %ld Bilder gezeigt, %ld übersprungen", vid.shown, vid.dropped);
    }
    return NULL;
}

static int video_started;

static void video_init(struct app *a)
{
    int p[2];
    if (pipe2(p, O_CLOEXEC | O_NONBLOCK) < 0)
        return;
    vid.pipe_r = p[0];
    vid.pipe_w = p[1];
    vid.W = a->W;
    vid.H = a->H;
    vid.red_first = a->fb->var.red.offset == 0;
    vid.buf[0] = malloc((size_t)a->W * a->H * 4);
    vid.buf[1] = malloc((size_t)a->W * a->H * 4);
    if (!vid.buf[0] || !vid.buf[1])
        return;
    av_log_set_level(AV_LOG_QUIET);
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &at, video_thread, NULL) == 0)
        video_started = 1;
    pthread_attr_destroy(&at);
}

/* ---------- Voice memo: recording from the microphone ---------- */
//
// Uplink sequences also taken from the stock audio driver. The built-in microphone
// is on the second ADC channel (right) with input select 0x0702[7:4] = 4 (found with mictest).
// Recorded at 48 kHz stereo, saved as the microphone channel only at 16 kHz mono
// (3 samples averaged): enough for speech at a third of the size.

#define EAC_ALLOC_ADC   _IOWR(EAC_M, 0x16, unsigned int)
#define EAC_FREE_ADC    _IOWR(EAC_M, 0x17, unsigned int)
#define EAC_ADC_CLOCK   _IOWR(EAC_M, 0x53, int)
#define EAC_MEM_VUL     2
#define REC_RATE        16000
#define REC_MAX_GAIN    48

static struct {
    pthread_mutex_t m;
    int running;
    int stop, cancel;
    int level;
    long ms;
    char path[512];
} rec = { .m = PTHREAD_MUTEX_INITIALIZER };

static void wav_header(FILE *f, uint32_t samples)
{
    uint32_t data = samples * 2, v;
    uint16_t s;
    fseek(f, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, f); v = 36 + data; fwrite(&v, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    v = 16; fwrite(&v, 4, 1, f); s = 1; fwrite(&s, 2, 1, f); s = 1; fwrite(&s, 2, 1, f);
    v = REC_RATE; fwrite(&v, 4, 1, f); v = REC_RATE * 2; fwrite(&v, 4, 1, f);
    s = 2; fwrite(&s, 2, 1, f); s = 16; fwrite(&s, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
}

static void *rec_thread(void *arg)
{
    (void)arg;
    FILE *f = fopen(rec.path, "w+b");
    if (!f) {
        pthread_mutex_lock(&rec.m);
        rec.running = 0;
        pthread_mutex_unlock(&rec.m);
        return NULL;
    }
    wav_header(f, 0);
    eac_node();
    int fd = open("/dev/eac", O_RDWR | O_CLOEXEC);
    au_log("Aufnahme %s: fd=%d", rec.path, fd);
    int saved_fd = hw_fd;
    if (fd >= 0) {
        hw_fd = fd;
        ioctl(fd, EAC_CLOCK, 1);
        ioctl(fd, EAC_26M_CLOCK, 1);
        ioctl(fd, EAC_ANA_CLOCK, 1);
        ioctl(fd, EAC_ADC_CLOCK, 1);
        ioctl(fd, EAC_ALLOC_ADC, EAC_BUF);
        ioctl(fd, EAC_START_MEMIF, EAC_MEM_VUL);
        afe_w(0x014, 10 << 16, 0xf << 16);
        afe_w(0x014, 0, 1u << 27);
        afe_w(0x02c, (1 << 0) | (1 << 3), (1 << 0) | (1 << 3));
        afe_w(0x3a0, 10 << 8, 0xf << 8);
        afe_w(0x3b0, AU_CHUNK, 0xffffffff);
        afe_w(0x3a0, 1 << 1, 1 << 1);
        afe_w(0x120, 0, 1);
        afe_w(0x114, 0x1e0000, 0x1e0000);
        afe_w(0x138, 0x03f87201, 0xffffffff);
        afe_w(0x13c, 0xc00, 0xc00);
        afe_w(0x114, 1, 1);
        afe_w(0x124, 1, 1);
        ana_w(0x010c, 0x100, 0x100);
        ana_w(0x4028, (3 << 10) | 0x3000 | 0x2f, 0xffff);
        ana_w(0x4002, 1 << 4, 1 << 4);
        ana_w(0x4016, ((ana_r(0x4016) & 1) ^ 1) << 8, 0x100);
        ana_w(0x4000, 2, 2);
        ana_w(0x0700, 0x7800, 0x7f80);
        ana_w(0x0704, 0x00f0, 0x00ff);
        ana_w(0x0706, 0x100, 0x100);
        ana_w(0x0700, 0x4, 0xf);
        ana_w(0x0706, 0x200, 0x200);
        ana_w(0x0702, 0x40, 0xf0);
        ana_w(0x0702, 0x0200, 0x0700);
        ana_w(0x0700, 0x0020, 0x0070);
        ana_w(0x0710, 0x0008, 0x0008);
        ana_w(0x0700, 0x0180, 0x0180);
        ana_w(0x0704, 0x0003, 0x0003);
        afe_w(0x010, (1 << 3) | 1, (1 << 3) | 1);
        hw_fd = saved_fd;
    }
    static int16_t in[AU_CHUNK * 2], out[AU_CHUNK];
    uint32_t samples = 0;
    int peak_all = 0;
    float dc_x = 0, dc_y = 0;
    int skip = 48000 / 5 / AU_CHUNK;
    for (;;) {
        pthread_mutex_lock(&rec.m);
        int stop = rec.stop;
        pthread_mutex_unlock(&rec.m);
        if (stop)
            break;
        int frames = AU_CHUNK;
        if (fd >= 0) {
            ssize_t n = read(fd, in, sizeof in);
            if (n <= 0) {
                usleep(20000);
                continue;
            }
            frames = (int)(n / 4);
        } else {
            memset(in, 0, sizeof in);
#ifdef REC_TEST_SIGNAL
            static double ph;
            for (int i = 0; i < AU_CHUNK; i++) { in[2 * i + 1] = (int16_t)(100 + 300 * sin(ph)); ph += 2 * M_PI * 440 / 48000; }
#endif
            usleep(AU_CHUNK * 1000000 / 48000);
        }
        if (skip > 0) {
            skip--;
            continue;
        }
        int n3 = frames / 3, peak = 0;
        for (int i = 0; i < n3; i++) {
            float x = (in[6 * i + 1] + in[6 * i + 3] + in[6 * i + 5]) / 3.0f;
            dc_y = x - dc_x + 0.995f * dc_y;
            dc_x = x;
            int v = (int)dc_y;
            v = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
            out[i] = (int16_t)v;
            if (abs(v) > peak) peak = abs(v);
        }
        if (peak > peak_all)
            peak_all = peak;
        fwrite(out, 2, n3, f);
        samples += n3;
        int lvl = 0;
        for (int p = peak; p > 128 && lvl < 100; p >>= 1) lvl += 12;
        pthread_mutex_lock(&rec.m);
        rec.level = lvl > 100 ? 100 : lvl;
        rec.ms = (long)samples * 1000 / REC_RATE;
        pthread_mutex_unlock(&rec.m);
    }
    if (fd >= 0) {
        hw_fd = fd;
        ana_w(0x0700, 0, 0x180);
        ana_w(0x0704, 0, 0x3);
        ana_w(0x0700, 0, 0x7f80);
        ana_w(0x0704, 0xc0, 0xff);
        ana_w(0x0706, 0, 0x300);
        ana_w(0x0710, 0, 0x8);
        ana_w(0x4000, 0, 2);
        if (saved_fd < 0)
            ana_w(0x010a, 0x100, 0x100);
        afe_w(0x010, 0, 1 << 3);
        afe_w(0x3a0, 0, 1 << 1);
        afe_w(0x114, 0, 1);
        ioctl(fd, EAC_STBY_MEMIF, EAC_MEM_VUL);
        ioctl(fd, EAC_FREE_ADC, 0);
        ioctl(fd, EAC_ADC_CLOCK, 0);
        ioctl(fd, EAC_ANA_CLOCK, 0);
        ioctl(fd, EAC_26M_CLOCK, 0);
        ioctl(fd, EAC_CLOCK, 0);
        hw_fd = saved_fd;
        close(fd);
    }
    // Normalise: the loudest point ends up just below full scale
    int gain16 = peak_all > 0 ? 29000 * 16 / peak_all : 16;
    if (gain16 > REC_MAX_GAIN * 16) gain16 = REC_MAX_GAIN * 16;
    if (gain16 > 16 && samples > 0) {
        static int16_t blk[4096];
        long pos = 44;
        for (uint32_t done = 0; done < samples;) {
            uint32_t n = samples - done > 4096 ? 4096 : samples - done;
            fseek(f, pos, SEEK_SET);
            if (fread(blk, 2, n, f) != n)
                break;
            for (uint32_t i = 0; i < n; i++) {
                int v = blk[i] * gain16 / 16;
                blk[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
            }
            fseek(f, pos, SEEK_SET);
            fwrite(blk, 2, n, f);
            pos += n * 2;
            done += n;
        }
    }
    au_log("Aufnahme: Spitze %d, Verstärkung x%.1f", peak_all, gain16 / 16.0);
    wav_header(f, samples);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    pthread_mutex_lock(&rec.m);
    int cancel = rec.cancel;
    rec.running = 0;
    pthread_mutex_unlock(&rec.m);
    if (cancel || samples < REC_RATE / 4)
        unlink(rec.path);
    au_log("Aufnahme %s: %u Samples%s", rec.path, samples, cancel ? " (verworfen)" : "");
    return NULL;
}

static int rec_start(const char *path)
{
    pthread_mutex_lock(&rec.m);
    if (rec.running) {
        pthread_mutex_unlock(&rec.m);
        return 0;
    }
    snprintf(rec.path, sizeof rec.path, "%s", path);
    rec.running = 1;
    rec.stop = rec.cancel = 0;
    rec.level = 0;
    rec.ms = 0;
    pthread_mutex_unlock(&rec.m);
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    int ok = pthread_create(&t, &at, rec_thread, NULL) == 0;
    pthread_attr_destroy(&at);
    if (!ok) {
        pthread_mutex_lock(&rec.m);
        rec.running = 0;
        pthread_mutex_unlock(&rec.m);
    }
    return ok;
}

// Stop and wait until the file is written (at most ~2 s)
static void rec_stop(int cancel)
{
    pthread_mutex_lock(&rec.m);
    rec.stop = 1;
    rec.cancel = cancel;
    pthread_mutex_unlock(&rec.m);
    for (int i = 0; i < 100; i++) {
        pthread_mutex_lock(&rec.m);
        int r = rec.running;
        pthread_mutex_unlock(&rec.m);
        if (!r)
            break;
        usleep(20000);
    }
}

/* ---------- Icons ---------- */

static void ui_disc(struct app *a, int cx, int cy, int r, uint32_t c)
{
    float rr = (r + 0.5f) * (r + 0.5f);
    for (int dy = -r; dy <= r; dy++) {
        int h = (int)sqrtf(rr - dy * dy);
        ui_rect(a, cx - h, cy + dy, 2 * h + 1, 1, c);
    }
}

static void ui_frame(struct app *a, int x, int y, int w, int h, int t, uint32_t c)
{
    ui_rect(a, x, y, w, t, c);
    ui_rect(a, x, y + h - t, w, t, c);
    ui_rect(a, x, y, t, h, c);
    ui_rect(a, x + w - t, y, t, h, c);
}

static void icon_line(struct app *a, int x0, int y0, int x1, int y1, int w, uint32_t c)
{
    ui_line(a, x0, y0, x1, y1, w, c, 0, 0, a->LW, a->LH);
}

// Sun (brightness): disc with eight rays
static void draw_sun(struct app *a, int cx, int cy, int r, uint32_t c)
{
    ui_disc(a, cx, cy, r, c);
    for (int i = 0; i < 8; i++) {
        float ang = i * (float)M_PI / 4;
        icon_line(a, cx + (int)lroundf(cosf(ang) * (r + 6)), cy + (int)lroundf(sinf(ang) * (r + 6)),
                  cx + (int)lroundf(cosf(ang) * (r + 13)), cy + (int)lroundf(sinf(ang) * (r + 13)), 5, c);
    }
}

// Gear (settings): ring with eight square teeth
static void draw_gear(struct app *a, int cx, int cy, int r, uint32_t c, uint32_t bg)
{
    for (int i = 0; i < 8; i++) {
        float ang = i * (float)M_PI / 4;
        float ca = cosf(ang), sa = sinf(ang), px = -sa, py = ca;
        for (float d = r - 2; d <= r + 6; d += 0.5f)
            for (float q = -3.5f; q <= 3.5f; q += 0.5f)
                ui_rect(a, cx + (int)lroundf(ca * d + px * q), cy + (int)lroundf(sa * d + py * q), 1, 1, c);
    }
    ui_disc(a, cx, cy, r, c);
    ui_disc(a, cx, cy, r / 2, bg);
}

// Page: sheet with dog-ear and text lines
static void draw_page_icon_w(struct app *a, int cx, int cy, int w, uint32_t c)
{
    int h = w * 4 / 3, x = cx - w / 2, y = cy - h / 2, f = w * 11 / 30, t = w >= 40 ? 4 : 3;
    ui_rect(a, x, y, t, h, c);
    ui_rect(a, x, y + h - t, w, t, c);
    ui_rect(a, x + w - t, y + f, t, h - f, c);
    ui_rect(a, x, y, w - f, t, c);
    for (int j = 0; j < f; j++)
        ui_rect(a, x + w - f, y + j, j + 1, 1, c);
    for (int i = 0; i < 3; i++)
        ui_rect(a, x + w * 8 / 30, y + h * 18 / 40 + i * h * 7 / 40, w - 2 * (w * 8 / 30), t, c);
}

static void draw_page_icon(struct app *a, int cx, int cy, uint32_t c, uint32_t bg)
{
    (void)bg;
    draw_page_icon_w(a, cx, cy, 30, c);
}

// Curved arrow on a circle (angles in radians, increasing clockwise)
static void arc_arrow(struct app *a, int cx, int cy, int r, float a0, float a1, uint32_t c)
{
    const float half = 1.8f;
    for (int y = cy - r - 3; y <= cy + r + 3; y++)
        for (int x = cx - r - 3; x <= cx + r + 3; x++) {
            float dx = x + 0.5f - cx, dy = y + 0.5f - cy, d = sqrtf(dx * dx + dy * dy);
            if (fabsf(d - r) > half)
                continue;
            float t = atan2f(dy, dx);
            if (t >= a0 && t <= a1 + 3.0f / r)
                ui_rect(a, x, y, 1, 1, c);
        }
    float ex = cx + 0.5f + cosf(a1) * r, ey = cy + 0.5f + sinf(a1) * r;
    float tx = -sinf(a1), ty = cosf(a1);
    float nx = cosf(a1), ny = sinf(a1);
    float L = 10, W = 7.5f;
    float p0x = ex + tx * L, p0y = ey + ty * L;
    float bx = ex - tx * 2, by = ey - ty * 2;
    float p1x = bx + nx * W, p1y = by + ny * W;
    float p2x = bx - nx * W, p2y = by - ny * W;
    int bx0 = (int)floorf(fminf(p0x, fminf(p1x, p2x))), bx1 = (int)ceilf(fmaxf(p0x, fmaxf(p1x, p2x)));
    int by0 = (int)floorf(fminf(p0y, fminf(p1y, p2y))), by1 = (int)ceilf(fmaxf(p0y, fmaxf(p1y, p2y)));
    for (int y = by0; y <= by1; y++)
        for (int x = bx0; x <= bx1; x++) {
            float px = x + 0.5f, py = y + 0.5f;
            float d1 = (p1x - p0x) * (py - p0y) - (p1y - p0y) * (px - p0x);
            float d2 = (p2x - p1x) * (py - p1y) - (p2y - p1y) * (px - p1x);
            float d3 = (p0x - p2x) * (py - p2y) - (p0y - p2y) * (px - p2x);
            if ((d1 >= 0 && d2 >= 0 && d3 >= 0) || (d1 <= 0 && d2 <= 0 && d3 <= 0))
                ui_rect(a, x, y, 1, 1, c);
        }
}

// Rotate: device in the middle, two curved arrows around it
static void draw_rotate_icon(struct app *a, int cx, int cy, uint32_t c)
{
    int w = 18, h = 30;
    ui_frame(a, cx - w / 2, cy - h / 2, w, h, 3, c);
    ui_rect(a, cx - 3, cy + h / 2 - 7, 6, 2, c);
    float pi = (float)M_PI;
    arc_arrow(a, cx, cy, 24, -pi * 0.45f, -pi * 0.12f, c);
    arc_arrow(a, cx, cy, 24, pi * 0.55f, pi * 0.88f, c);
}

// Small battery indicator, right-aligned at x_right; returns its left edge
static int draw_battery_small(struct app *a, int x_right, int cy)
{
    int cap = read_int_file(BAT_CAP, -1);
    char status[32], buf[16];
    read_str_file(BAT_STATUS, status, sizeof status);
    int charging = strcmp(status, "Charging") == 0 || strcmp(status, "Full") == 0;
    int bw = 46, bh = 24, bx = x_right - bw - 5, by = cy - bh / 2;
    uint32_t frame = fb_color(a->fb, 0xDD, 0xDD, 0xDD);
    ui_rect(a, bx + bw, cy - 6, 5, 12, frame);
    ui_rect(a, bx, by, bw, bh, frame);
    ui_rect(a, bx + 3, by + 3, bw - 6, bh - 6, a->c_panel);
    if (cap >= 0) {
        uint32_t c = charging ? fb_color(a->fb, 0x40, 0xC0, 0x60)
                   : cap <= 15 ? fb_color(a->fb, 0xE0, 0x40, 0x30) : frame;
        ui_rect(a, bx + 5, by + 5, (bw - 10) * (cap > 100 ? 100 : cap) / 100, bh - 10, c);
        snprintf(buf, sizeof buf, "%d %%", cap);
    } else {
        snprintf(buf, sizeof buf, "?");
    }
    float tw = text_width(a, buf, 26);
    int tx = bx - 10 - (int)tw;
    draw_text(a, tx, cy + 9, 26, 0xDDDDDD, buf);
    return tx;
}

static void draw_icon_button(struct app *a, int x, int y, int w, int h, int icon)
{
    ui_rect(a, x, y, w, h, a->c_button);
    if (icon == 0)
        draw_rotate_icon(a, x + w / 2, y + h / 2, a->c_white);
}

static void draw_chevron(struct app *a, int x, int y, int h, uint32_t c);
// Single-page files (images): no page slider or page number -> lower menu.
// EPUB/TXT: extra row for the font size -> taller menu.
static int menu_single(struct app *a) { return a->pages <= 1 && !a->reflow; }
static int menu_extra(struct app *a) { return a->reflow ? 90 : 0; }
static int menu_h(struct app *a) { return MENU_H + menu_extra(a) - (menu_single(a) ? 90 : 0); }
static int menu_shift(struct app *a) { return (menu_single(a) ? 90 : 0) - menu_extra(a); }

static void icon_pencil(struct app *a, int cx, int cy, uint32_t c);

static int is_txt(struct app *a)
{
    size_t n = strlen(a->path);
    return n > 4 && strcasecmp(a->path + n - 4, ".txt") == 0;
}

// x of the edit (pen) button; bw = width of the battery indicator
static int edit_btn_x(struct app *a, float bw)
{
    return a->LW - 30 - (int)bw - 20 - 80;
}

static void draw_menu(struct app *a)
{
    int W = a->LW, y0 = a->LH - menu_h(a), sh = menu_shift(a);
    char buf[256];

    ui_rect(a, 0, y0, W, menu_h(a), a->c_panel);
    ui_rect(a, 0, y0, W, 2, a->c_blue);

    // Row 1: battery on the right, book title on the left
    float bw = W - 30 - draw_battery_small(a, W - 30, y0 + 50);

    // TXT: edit button left of the battery
    int edit_w = 0;
    if (is_txt(a)) {
        int ex = edit_btn_x(a, bw);
        ui_rect(a, ex, y0 + 18, 80, 64, a->c_button);
        icon_pencil(a, ex + 40, y0 + 50, a->c_white);
        edit_w = 100;
    }
    char title[512];
    book_title(a, title, sizeof title, 40, W - 90 - bw - edit_w);
    draw_text(a, 30, y0 + 64, 40, 0xFFFFFF, title);

    // Row 2: page slider (only with several pages)
    int shown = a->drag == DRAG_PAGE ? a->drag_page : a->page;
    if (!menu_single(a)) {
        draw_page_icon(a, 58, y0 + 145, a->c_white, a->c_panel);
        draw_slider(a, y0 + 145, a->pages > 1 ? (float)shown / (a->pages - 1) : 0);
    }
    // EPUB/TXT: font size
    if (a->reflow) {
        int em = a->drag == DRAG_FONT ? a->drag_em : a->em10;
        draw_text(a, 32, y0 + 247, 22, 0xFFFFFF, "A");
        draw_text(a, 52, y0 + 247, 34, 0xFFFFFF, "A");
        draw_slider(a, y0 + 235, (float)(em - EM_MIN) / (EM_MAX - EM_MIN));
    }

    // Row 3: brightness
    draw_sun(a, 58, y0 + 235 - sh, 10, a->c_white);
    draw_slider(a, y0 + 235 - sh, (a->brightness - 10) / 245.0f);

    // Row 4: [‹ Library] [page number] [Rotate]
    int x, w, by = y0 + MENU_BTN_Y - sh;
    button_geom(a, 0, &x, &w);
    ui_rect(a, x, by, w, MENU_BTN_H, a->c_button);
    {
        float tw = text_width(a, tr(S_LIBRARY), 28);
        int gx = x + (w - (int)tw - 32) / 2;
        draw_chevron(a, gx, by + MENU_BTN_H / 2 - 9, 18, a->c_white);
        draw_text(a, gx + 32, by + MENU_BTN_H / 2 + 10, 28, 0xFFFFFF, tr(S_LIBRARY));
    }
    if (!menu_single(a)) {
        button_geom(a, 1, &x, &w);
        snprintf(buf, sizeof buf, "%d / %d", shown + 1, a->pages);
        draw_button(a, x, by, w, MENU_BTN_H, buf, 32);
    }
    button_geom(a, 2, &x, &w);
    draw_icon_button(a, x, by, w, MENU_BTN_H, 0);
}

/* ---------- Numpad for page input ---------- */

#define NP_KW   200
#define NP_KH   100
#define NP_GAP  16
#define NP_DISP 130

static void numpad_origin(struct app *a, int *x0, int *y0)
{
    int w = 3 * NP_KW + 2 * NP_GAP;
    int h = NP_DISP + 4 * NP_KH + 3 * NP_GAP;
    *x0 = (a->LW - w) / 2;
    *y0 = (a->LH - h) / 2;
}

static const char *np_keys[12] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "<", "0", "OK" };

static void draw_numpad(struct app *a)
{
    int x0, y0;
    numpad_origin(a, &x0, &y0);
    int w = 3 * NP_KW + 2 * NP_GAP;
    int h = NP_DISP + 4 * NP_KH + 3 * NP_GAP;

    ui_rect(a, x0 - 30, y0 - 30, w + 60, h + 60, a->c_panel);
    ui_rect(a, x0 - 30, y0 - 30, w + 60, 3, a->c_blue);

    char buf[48];
    draw_text(a, x0, y0 + 30, 26, 0xBBBBBB, tr(S_GOTO_TITLE));
    draw_text(a, x0, y0 + 95, 56, 0xFFFFFF, a->np_buf);
    {
        char pre[8];
        snprintf(pre, sizeof pre, "%.*s", a->np_cur, a->np_buf);
        ui_rect(a, x0 + (int)text_width(a, pre, 56) + 2, y0 + 48, 4, 56, a->c_blue);
    }
    snprintf(buf, sizeof buf, "/ %d", a->pages);
    draw_text(a, x0 + w - text_width(a, buf, 36), y0 + 95, 36, 0xBBBBBB, buf);

    for (int i = 0; i < 12; i++) {
        int kx = x0 + (i % 3) * (NP_KW + NP_GAP);
        int ky = y0 + NP_DISP + (i / 3) * (NP_KH + NP_GAP);
        draw_button(a, kx, ky, NP_KW, NP_KH, np_keys[i], 44);
    }
}

// Evaluate a tap on the numpad; returns the key (-1 = miss)
static int numpad_hit(struct app *a, int x, int y)
{
    int x0, y0;
    numpad_origin(a, &x0, &y0);
    for (int i = 0; i < 12; i++) {
        int kx = x0 + (i % 3) * (NP_KW + NP_GAP);
        int ky = y0 + NP_DISP + (i / 3) * (NP_KH + NP_GAP);
        if (x >= kx && x < kx + NP_KW && y >= ky && y < ky + NP_KH)
            return i;
    }
    int w = 3 * NP_KW + 2 * NP_GAP;
    int h = NP_DISP + 4 * NP_KH + 3 * NP_GAP;
    if (x >= x0 - 30 && x < x0 + w + 30 && y >= y0 - 30 && y < y0 + h + 30)
        return -2;
    return -1;
}

/* ---------- Splash screen and about page ---------- */

static void draw_title(struct app *a, int y)
{
    const char *title = "Pixi-Reader";
    draw_centered(a, y, 84, 0x1A1A1A, title);
    ui_rect(a, a->LW / 2 - 120, y + 30, 240, 6, a->c_blue);
    draw_centered(a, y + 100, 36, 0x3080E0, "made by Fabian Saad");
}

static void draw_about(struct app *a)
{
    char buf[128];
    // Landscape is only 800 px high: start higher, gaps at s percent
    int land = a->LW > a->LH;
    int y = land ? 110 : a->LH / 2 - 340, s = land ? 85 : 100;
    ui_rect(a, 0, 0, a->LW, a->LH, a->c_white);
    draw_title(a, y);
    draw_centered(a, y + 200 * s / 100, 28, 0x404040, tr(S_ABOUT_DESC));
    snprintf(buf, sizeof buf, "Version %s", VERSION);
    draw_centered(a, y + 300 * s / 100, 28, 0x404040, buf);
    draw_centered(a, y + 350 * s / 100, 28, 0x404040, tr(S_ABOUT_BUILT));
    draw_centered(a, y + 460 * s / 100, 26, 0x707070, tr(S_ABOUT_HW));
    draw_centered(a, y + 505 * s / 100, 24, 0x707070, "Alcatel Pixi 3 (8) · MediaTek MT8127");
    draw_centered(a, y + 545 * s / 100, 24, 0x707070, "Linux 3.10 · MuPDF 1.24.10");
    draw_centered(a, y + 660 * s / 100, 30, 0x3080E0, "fabiansaad.com");
    draw_centered(a, a->LH - (land ? 50 : 80), 24, 0xA0A0A0, tr(S_TAP_CLOSE));
}

/* ---------- Zoom ---------- */
//
// When zoomed, only a region slightly larger than the screen around the
// visible part is rendered, never the whole page.
// "Zoom page" = whole page at scale s = s0 * zoom, in pixels.
//   zw x zh   size of the zoom page
//   zx, zy    top-left corner of the screen on the zoom page
//   rx, ry    top-left corner of the rendered region on the zoom page
//   rw x rh   size of the region
// In landscape the region is stored already rotated, so copying it to the screen
// works row by row.

static long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000L + t.tv_nsec / 1000000;
}

// Clamp the view to the zoom page; smaller pages are centred
static void clamp_view(struct app *a, int zw, int zh, int *zx, int *zy)
{
    int maxx = zw - a->LW, maxy = zh - (a->LH - BAR_H);
    if (maxx < 0) *zx = maxx / 2; else { if (*zx < 0) *zx = 0; if (*zx > maxx) *zx = maxx; }
    if (maxy < 0) *zy = maxy / 2; else { if (*zy < 0) *zy = 0; if (*zy > maxy) *zy = maxy; }
}

static void clamp_zoom_view(struct app *a)
{
    clamp_view(a, a->zw, a->zh, &a->zx, &a->zy);
}

// Screen point (logical) -> point on the page (PDF units)
static void screen_to_page(struct app *a, float lx, float ly, float *u, float *v)
{
    if (a->zoom > 1) {
        float s = a->s0 * a->zoom;
        *u = (a->zx + lx) / s;
        *v = (a->zy + ly) / s;
    } else {
        float oy = a->rot ? a->oy0 - a->scroll : a->oy0;
        *u = (lx - a->ox0) / a->s0;
        *v = (ly - oy) / a->s0;
    }
}

// View for zoom z so that page point (u, v) is at screen point (lx, ly)
static void view_for(struct app *a, float z, float u, float v, float lx, float ly,
                     int *zw, int *zh, int *zx, int *zy)
{
    float s = a->s0 * z;
    *zw = (int)(a->pw * s);
    *zh = (int)(a->ph * s);
    *zx = (int)lroundf(u * s - lx);
    *zy = (int)lroundf(v * s - ly);
    clamp_view(a, *zw, *zh, zx, zy);
}

// Is the visible part of the page fully inside the rendered region?
static int view_in_region(struct app *a)
{
    int x0 = a->zx < 0 ? 0 : a->zx, y0 = a->zy < 0 ? 0 : a->zy;
    int x1 = a->zx + a->LW > a->zw ? a->zw : a->zx + a->LW;
    int y1 = a->zy + a->LH > a->zh ? a->zh : a->zy + a->LH;
    return x0 >= a->rx && y0 >= a->ry && x1 <= a->rx + a->rw && y1 <= a->ry + a->rh;
}

// Render a region around the visible area (cost independent of the zoom factor)
static void render_region(struct app *a)
{
    fz_context *ctx = a->ctx;
    fz_pixmap *pix = NULL;
    fz_device *dev = NULL;
    fz_var(pix);
    fz_var(dev);

    ui_rect(a, a->LW - 40, 10, 30, 30, a->c_orange);
    fb_show(a->fb);
    long t0 = now_ms();

    int rw = a->LW * REGION_NUM / REGION_DEN, rh = a->LH * REGION_NUM / REGION_DEN;
    if (rw > a->zw) rw = a->zw;
    if (rh > a->zh) rh = a->zh;
    int rx = a->zx + a->LW / 2 - rw / 2;
    int ry = a->zy + a->LH / 2 - rh / 2;
    if (rx > a->zw - rw) rx = a->zw - rw;
    if (ry > a->zh - rh) ry = a->zh - rh;
    if (rx < 0) rx = 0;
    if (ry < 0) ry = 0;

    fz_try(ctx) {
        uint8_t *nb = realloc(a->zbuf, (size_t)rw * rh * 4);
        if (!nb)
            fz_throw(ctx, FZ_ERROR_GENERIC, "kein Speicher für Zoom");
        a->zbuf = nb;
        a->rx = rx; a->ry = ry; a->rw = rw; a->rh = rh;
        a->zrot = a->rot;

        fz_display_list *list = get_dlist(a);
        fz_rect b = a->pbox;
        float s = a->s0 * a->zoom;
        fz_matrix m = fz_scale(s, s);
        m = fz_pre_translate(m, -b.x0, -b.y0);
        m = fz_concat(m, fz_translate(-rx, -ry));
        if (a->rot) {
            pix = fz_new_pixmap_with_data(ctx, fz_device_bgr(ctx), rh, rw, NULL, 1, rh * 4, a->zbuf);
            m = fz_concat(m, fz_make_matrix(0, 1, -1, 0, rh, 0));
        } else {
            pix = fz_new_pixmap_with_data(ctx, fz_device_bgr(ctx), rw, rh, NULL, 1, rw * 4, a->zbuf);
        }
        fz_clear_pixmap_with_value(ctx, pix, 0xFF);
        dev = fz_new_draw_device(ctx, fz_identity, pix);
        fz_run_display_list(ctx, list, dev, m, fz_infinite_rect, NULL);
        fz_close_device(ctx, dev);
    }
    fz_always(ctx) {
        fz_drop_device(ctx, dev);
        fz_drop_pixmap(ctx, pix);
    }
    fz_catch(ctx) {
        log_msg("<3>pixi: Zoom: %s\n", fz_caught_message(ctx));
        a->zoom = 1;
        a->rw = a->rh = 0;
    }
    a->last_render_ms = now_ms() - t0;
}

// Set zoom factor z; page point (u, v) ends up at screen point (lx, ly)
static void zoom_to(struct app *a, float z, float u, float v, float lx, float ly)
{
    if (z > ZOOM_MAX) z = ZOOM_MAX;
    a->zoom = z;
    view_for(a, z, u, v, lx, ly, &a->zw, &a->zh, &a->zx, &a->zy);
    render_region(a);
}

// Double tap: zoom to ZOOM_LEVEL, the tapped point stays under the finger
static void zoom_in(struct app *a, int lx, int ly)
{
    float u, v;
    screen_to_page(a, lx, ly, &u, &v);
    zoom_to(a, ZOOM_LEVEL, u, v, lx, ly);
}

// Back to the normal view; in landscape (u, v) stays at (lx, ly)
static void zoom_out_at(struct app *a, float u, float v, float lx, float ly)
{
    a->zoom = 1;
    if (a->rot && a->tall) {
        int zw, zh, zx, zy;
        view_for(a, 1, u, v, lx, ly, &zw, &zh, &zx, &zy);
        int sc = zy + (int)lroundf(a->oy0), max = a->tall_cols - a->W;
        a->scroll = sc < 0 ? 0 : sc > max ? max : sc;
    }
}

static void zoom_out(struct app *a)
{
    float u, v;
    screen_to_page(a, a->LW / 2, a->LH / 2, &u, &v);
    zoom_out_at(a, u, v, a->LW / 2, a->LH / 2);
}

// An image a view can be copied from.
// Logical source coordinate (sx, sy) = page point * scale + off.
struct src {
    const uint32_t *mem;
    int w, h;
    int stride;
    int rot;
    float scale, offx, offy;
};

static struct src src_region(struct app *a)
{
    struct src s = { (const uint32_t *)a->zbuf, a->rw, a->rh, a->zrot ? a->rh : a->rw, a->zrot,
                     a->s0 * a->zoom, -a->rx, -a->ry };
    return s;
}

static struct src src_page(struct app *a)
{
    if (a->rot) {
        struct src s = { (const uint32_t *)a->tall, a->H, a->tall_cols, a->tall_cols, 1,
                         a->s0, a->ox0, a->oy0 };
        return s;
    }
    struct src s = { (const uint32_t *)a->pagebuf, a->W, a->H, a->W, 0, a->s0, a->ox0, a->oy0 };
    return s;
}

// Fill a table for the linear mapping q = f * l + o (outside [0, n) -> -1)
static void make_table(int *t, int len, float f, float o, int n)
{
    for (int l = 0; l < len; l++) {
        int q = (int)floorf(f * l + o);
        t[l] = (q >= 0 && q < n) ? q : -1;
    }
}

// Copy the view (zoom z, corner zx/zy) from source q to the screen.
// The mapping is separable per axis -> two precomputed tables; the inner loop only copies.
static void blit_src(struct app *a, const struct src *q, float z, int zx, int zy)
{
    float f = q->scale / (a->s0 * z);
    int *sxt = a->sxt, *syt = a->syt, *ct = a->ct;
    uint32_t fill = a->c_white;
    make_table(sxt, a->LW, f, zx * f + q->offx, q->w);
    make_table(syt, a->LH, f, zy * f + q->offy, q->h);

    if (!a->rot) {
        for (int ly = 0; ly < a->LH; ly++) {
            uint32_t *dst = (uint32_t *)(a->fb->mem + (size_t)ly * a->fb->fix.line_length);
            int sy = syt[ly];
            if (sy < 0) {
                for (int lx = 0; lx < a->LW; lx++) dst[lx] = fill;
                continue;
            }
            const uint32_t *row = q->rot ? NULL : q->mem + (size_t)sy * q->stride;
            for (int lx = 0; lx < a->LW; lx++)
                dst[lx] = sxt[lx] >= 0 ? row[sxt[lx]] : fill;
        }
        return;
    }
    // Landscape: physical row = logical column lx, physical column px = W-1-ly
    for (int px = 0; px < a->W; px++) {
        int sy = syt[a->W - 1 - px];
        ct[px] = sy >= 0 ? q->h - 1 - sy : -1;
    }
    for (int lx = 0; lx < a->LW; lx++) {
        uint32_t *dst = (uint32_t *)(a->fb->mem + (size_t)lx * a->fb->fix.line_length);
        int sx = sxt[lx];
        if (sx < 0) {
            for (int px = 0; px < a->W; px++) dst[px] = fill;
            continue;
        }
        const uint32_t *row = q->mem + (size_t)sx * q->stride;
        for (int px = 0; px < a->W; px++)
            dst[px] = ct[px] >= 0 ? row[ct[px]] : fill;
    }
}

// Draw the view: sharp from the region if it covers everything visible,
// otherwise briefly blurry from the normally rendered page - never grey gaps.
static void draw_view(struct app *a, float z, int zx, int zy)
{
    if (a->zoom > 1 && a->rw > 0 && a->zrot == a->rot) {
        struct src q = src_region(a);
        float s = a->s0 * z, f = q.scale / s;
        float zw = a->pw * s, zh = a->ph * s;
        float x0 = fmaxf(zx, 0), x1 = fminf(zx + a->LW, zw);
        float y0 = fmaxf(zy, 0), y1 = fminf(zy + a->LH, zh);
        if (x0 * f + q.offx >= -1 && x1 * f + q.offx <= q.w + 1 &&
            y0 * f + q.offy >= -1 && y1 * f + q.offy <= q.h + 1) {
            blit_src(a, &q, z, zx, zy);
            return;
        }
    }
    struct src p = src_page(a);
    blit_src(a, &p, z, zx, zy);
}

static void blit_zoom(struct app *a)
{
    draw_view(a, a->zoom, a->zx, a->zy);
}

/* ---------- Two-finger zoom ---------- */

static void pinch_start(struct app *a, float x0, float y0, float x1, float y1)
{
    a->pinching = 1;
    a->pinch_d0 = fmaxf(hypotf(x1 - x0, y1 - y0), 1);
    a->pinch_f = 1;
    a->pinch_m0x = a->pinch_mx = (x0 + x1) / 2;
    a->pinch_m0y = a->pinch_my = (y0 + y1) / 2;
    a->pinch_z0 = a->zoom;
    screen_to_page(a, a->pinch_m0x, a->pinch_m0y, &a->pinch_u, &a->pinch_v);
    a->pinch_frames = 0;
    a->pinch_tsum = a->pinch_tmax = 0;

    a->tap_pending = 0;
    a->scrolling = 0;
    a->tap_waiting = 0;
}

static int pinch_update(struct app *a, float x0, float y0, float x1, float y1)
{
    float f = hypotf(x1 - x0, y1 - y0) / a->pinch_d0;
    float z = a->pinch_z0 * f;
    if (z < 1) f = 1 / a->pinch_z0;
    if (z > ZOOM_MAX) f = ZOOM_MAX / a->pinch_z0;
    float mx = (x0 + x1) / 2, my = (y0 + y1) / 2;
    if (fabsf(f - a->pinch_f) < 0.01f && fabsf(mx - a->pinch_mx) < 2 && fabsf(my - a->pinch_my) < 2)
        return 0;
    a->pinch_f = f;
    a->pinch_mx = mx;
    a->pinch_my = my;
    return 1;
}

// Preview during the gesture: same calculation as the sharp render on release -> no jump
static void pinch_preview(struct app *a)
{
    long t0 = now_ms();
    float z = a->pinch_z0 * a->pinch_f;
    int zw, zh, zx, zy;
    view_for(a, z, a->pinch_u, a->pinch_v, a->pinch_mx, a->pinch_my, &zw, &zh, &zx, &zy);
    draw_view(a, z, zx, zy);
    fb_show(a->fb);
    long dt = now_ms() - t0;
    a->pinch_frames++;
    a->pinch_tsum += dt;
    if (dt > a->pinch_tmax) a->pinch_tmax = dt;
}

static void zoomlog(struct app *a, float z)
{
    if (!is_pid1)
        return;
    FILE *f = fopen(ZOOMLOG_FILE, "a");
    if (!f)
        return;
    fseek(f, 0, SEEK_END);
    if (ftell(f) < 32768)
        fprintf(f, "rot %d zoom %.2f->%.2f vorschau %d bilder, avg %ld ms, max %ld ms, scharf %ld ms\n",
                a->rot, a->pinch_z0, z, a->pinch_frames,
                a->pinch_frames ? a->pinch_tsum / a->pinch_frames : 0, a->pinch_tmax,
                z < 1.1f ? 0 : a->last_render_ms);
    fclose(f);
}

// Fingers lifted (or held still): render sharp at the new size
static void pinch_end(struct app *a)
{
    if (!a->pinching)
        return;
    a->pinching = 0;
    float z = a->pinch_z0 * a->pinch_f;
    if (z < 1.1f)
        zoom_out_at(a, a->pinch_u, a->pinch_v, a->pinch_mx, a->pinch_my);
    else
        zoom_to(a, z, a->pinch_u, a->pinch_v, a->pinch_mx, a->pinch_my);
    zoomlog(a, z);
}

static void draw_library(struct app *a);

static void draw_power_dialog(struct app *a);

static void draw_editor(struct app *a);
static void draw_player(struct app *a);
static void draw_video(struct app *a);
static void draw_recorder(struct app *a);
static void draw_volume_overlay(struct app *a);
static void draw_shot_overlay(struct app *a);

static void compose_base(struct app *a)
{
    if (a->about) {
        draw_about(a);
        fb_show(a->fb);
        return;
    }
    if (a->view == V_READER && a->sheet == SH_EDIT) {
        draw_editor(a);
        fb_show(a->fb);
        return;
    }
    if (a->view == V_LIB) {
        draw_library(a);
        if (a->vol_until) draw_volume_overlay(a);
        fb_show(a->fb);
        return;
    }
    if (a->view == V_PLAYER) {
        draw_player(a);
        if (a->vol_until) draw_volume_overlay(a);
        fb_show(a->fb);
        return;
    }
    if (a->view == V_REC) {
        draw_recorder(a);
        if (a->vol_until) draw_volume_overlay(a);
        fb_show(a->fb);
        return;
    }
    if (a->view == V_VIDEO) {
        draw_video(a);
        if (a->vol_until) draw_volume_overlay(a);
        fb_show(a->fb);
        return;
    }
    if (a->zoom > 1) {
        blit_zoom(a);
    } else if (a->rot && a->tall) {
        // Landscape: copy the visible part from the tall, already rotated buffer
        int c0 = a->tall_cols - a->scroll - a->W;
        for (int y = 0; y < a->H; y++)
            memcpy(a->fb->mem + (size_t)y * a->fb->fix.line_length,
                   a->tall + ((size_t)y * a->tall_cols + c0) * 4, a->W * 4);
    } else {
        // Portrait: copy the rendered page
        for (int y = 0; y < a->H; y++)
            memcpy(a->fb->mem + (size_t)y * a->fb->fix.line_length,
                   a->pagebuf + (size_t)y * a->W * 4, a->W * 4);
    }

    if (a->menu) {
        draw_menu(a);
    } else {
        int done = a->pages > 1 ? a->LW * a->page / (a->pages - 1) : a->LW;
        ui_rect(a, 0, a->LH - BAR_H, a->LW, BAR_H, a->c_light);
        ui_rect(a, 0, a->LH - BAR_H, done, BAR_H, a->c_blue);
    }
    if (a->numpad)
        draw_numpad(a);
    if (a->vol_until)
        draw_volume_overlay(a);
    fb_show(a->fb);
}

// Draw everything; the power-off dialog is always on top
static void compose(struct app *a)
{
    compose_base(a);
    if (a->pw_ask) {
        draw_power_dialog(a);
        fb_show(a->fb);
    }
    if (a->shot_until) {
        draw_shot_overlay(a);
        fb_show(a->fb);
    }
}

static void go_to_page(struct app *a, int p)
{
    if (p < 0 || p >= a->pages || p == a->page)
        return;
    a->page = p;
    a->scroll = 0;
    a->zoom = 1;
    render_page(a, 1);
    compose(a);
    save_last_page(a);
}

// Page forward/back. In landscape the finger scrolls within the page;
// taps turn the page (back lands at the end of the previous page).
static void forward(struct app *a)
{
    go_to_page(a, a->page + 1);
}

static void backward(struct app *a)
{
    if (a->page <= 0)
        return;
    a->page--;
    a->scroll = 0;
    a->zoom = 1;
    a->scroll_to_end = a->rot;
    render_page(a, 1);
    compose(a);
    save_last_page(a);
}

static void reflow_relayout(struct app *a);

static void toggle_rotation(struct app *a)
{
    set_rotation(a, !a->rot);
    write_int_file(ROT_FILE, a->rot);
    a->scroll = 0;
    a->zoom = 1;
    a->menu = 0;
    if (a->view == V_READER && a->reflow)
        reflow_relayout(a);
    else if (a->view == V_READER)
        render_page(a, 0);
    else
        a->lib_scroll = 0;
    compose(a);
}

/* ---------- microSD card ---------- */
//
// The internal eMMC is mmcblk0, the SD card usually mmcblk1 (looked up in /sys/block).
// Major/minor of the first partition come from sysfs; the device node is created here.
// Cards up to 32 GB are FAT32 (vfat); this kernel has no exFAT.
// The main loop checks every 2 s whether a card was inserted or removed.

#define SD_MOUNT "/sdcard"

static const char *sd_root = SD_MOUNT;
static char sd_name[32];
static int sd_fake;
static int usb_active;   // SD card lent to the PC as USB mass storage

static int sd_find(char *name, size_t len)
{
    DIR *d = opendir("/sys/block");
    if (!d)
        return 0;
    struct dirent *de;
    int found = 0;
    while ((de = readdir(d))) {
        int num;
        char rest[8];
        if (sscanf(de->d_name, "mmcblk%d%7s", &num, rest) == 1 && num != 0) {
            snprintf(name, len, "%.31s", de->d_name);
            found = 1;
            break;
        }
    }
    closedir(d);
    return found;
}

static int sd_mount(void)
{
    char name[32], path[96], devnum[32];
    if (!sd_find(name, sizeof name))
        return 0;
    // First partition, otherwise (no partition table) the whole device
    snprintf(path, sizeof path, "/sys/block/%s/%sp1/dev", name, name);
    read_str_file(path, devnum, sizeof devnum);
    if (!devnum[0]) {
        snprintf(path, sizeof path, "/sys/block/%s/dev", name);
        read_str_file(path, devnum, sizeof devnum);
    }
    unsigned maj, min;
    if (sscanf(devnum, "%u:%u", &maj, &min) != 2)
        return 0;
    mkdir("/dev/block", 0755);
    unlink("/dev/block/sdcard");
    mknod("/dev/block/sdcard", S_IFBLK | 0600, makedev(maj, min));
    mkdir(SD_MOUNT, 0775);

    unsigned long fl = MS_NOATIME | MS_NODEV | MS_NOSUID | MS_NOEXEC;
    const char *opts[] = { "utf8,shortname=mixed,umask=0002", "utf8,umask=0002", "umask=0002" };
    for (unsigned i = 0; i < sizeof opts / sizeof opts[0]; i++)
        if (mount("/dev/block/sdcard", SD_MOUNT, "vfat", fl, opts[i]) == 0) {
            snprintf(sd_name, sizeof sd_name, "%s", name);
            log_msg("<6>pixi: SD-Karte %s (%u:%u) eingebunden (vfat, %s)\n", name, maj, min, opts[i]);
            return 1;
        }
    if (mount("/dev/block/sdcard", SD_MOUNT, "ext4", fl, NULL) == 0) {
        snprintf(sd_name, sizeof sd_name, "%s", name);
        log_msg("<6>pixi: SD-Karte %s eingebunden (ext4)\n", name);
        return 1;
    }
    log_msg("<3>pixi: SD-Karte %s (%u:%u) lässt sich nicht einbinden\n", name, maj, min);
    return 0;
}

static int sd_mounted(void)
{
    return sd_fake || sd_name[0];
}

static int in_sd(const char *path)
{
    size_t n = strlen(sd_root);
    return sd_mounted() && strncmp(path, sd_root, n) == 0 && (path[n] == '/' || path[n] == 0);
}

// New files and folders go to the SD card if there is one, so they also show up
// on the PC over USB. Otherwise (or while the card is lent to the PC) they stay internal.
static const char *new_root(void)
{
    return sd_mounted() && !usb_active ? sd_root : lib_root;
}

// Top-level folders on the card that only contain system files
static int sd_hidden(const char *name)
{
    return strcmp(name, "LOST.DIR") == 0 || strcmp(name, "System Volume Information") == 0 ||
           strcmp(name, "Android") == 0;
}

/* ===================================================================== */
/*  Library                                                             */
/* ===================================================================== */
//
// Start screen: folders and books in lib_root (/data/books), with a
// "continue reading" row at the top. Thumbnails of the first page are rendered once
// and cached in THUMB_DIR; missing ones are rendered when the main loop is idle.

#define HDR_H     120
#define ROW_H     170
#define TH_W      100
#define TH_H      140

// Sort key: lower case, umlauts like their base letters
static void sort_key(const char *in, char *out, size_t len)
{
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && o + 3 < len; p++) {
        if (p[0] == 0xC3 && p[1]) {
            unsigned char c = p[1];
            const char *r = NULL;
            if (c == 0xA4 || c == 0x84) r = "a";
            else if (c == 0xB6 || c == 0x96) r = "o";
            else if (c == 0xBC || c == 0x9C) r = "u";
            else if (c == 0x9F) r = "ss";
            if (r) {
                for (; *r; r++) out[o++] = *r;
                p++;
                continue;
            }
        }
        out[o++] = tolower(*p);
    }
    out[o] = 0;
}

// Order like Windows Explorer: special characters, digits, letters
// (among the special characters: ".", then "-", then the rest).
static int name_rank(const char *n)
{
    unsigned char c = (unsigned char)n[0];
    if (c == '.') return 0;
    if (c == '-') return 1;
    if (c >= '0' && c <= '9') return 3;
    if (isalpha(c) || c == 0xC3) return 4;
    return 2;
}

static int name_order(const char *a, const char *b)
{
    int ra = name_rank(a), rb = name_rank(b);
    if (ra != rb)
        return ra - rb;
    char ka[300], kb[300];
    sort_key(a, ka, sizeof ka);
    sort_key(b, kb, sizeof kb);
    return strverscmp(ka, kb);
}

static int name_cmp(const void *pa, const void *pb)
{
    const struct entry *x = pa, *y = pb;
    if (x->kind != y->kind)
        return x->kind - y->kind;
    return name_order(x->name, y->name);
}

// Count PDFs in a folder including subfolders (at most 8 levels deep)
static int count_pdfs_depth(const char *dir, int depth)
{
    DIR *d = opendir(dir);
    if (!d)
        return 0;
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (is_hidden_name(de->d_name))
            continue;
        if (is_doc_name(de->d_name)) {
            n++;
            continue;
        }
        if (depth >= 8)
            continue;
        char sub[1024];
        struct stat st;
        snprintf(sub, sizeof sub, "%s/%s", dir, de->d_name);
        if (stat(sub, &st) == 0 && S_ISDIR(st.st_mode))
            n += count_pdfs_depth(sub, depth + 1);
    }
    closedir(d);
    return n;
}

static int count_pdfs(const char *dir)
{
    return count_pdfs_depth(dir, 0);
}

static void lib_free(struct app *a)
{
    for (int i = 0; i < a->nent; i++)
        free(a->ent[i].thumb);
    free(a->ent);
    a->ent = NULL;
    a->nent = 0;
}

static int thumb_from_cache(struct entry *e);

// Read one storage (internal or SD) for the current folder and merge it into the list;
// folders with the same name on both become one.
static void lib_scan(struct app *a, struct entry **pe, int *pn, int *pcap, const char *base, int sd)
{
    char dir[768];
    if (a->lib_dir[0])
        snprintf(dir, sizeof dir, "%s/%s", base, a->lib_dir);
    else
        snprintf(dir, sizeof dir, "%s", base);
    DIR *d = opendir(dir);
    if (!d)
        return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (is_hidden_name(de->d_name) || (sd && !a->lib_dir[0] && sd_hidden(de->d_name)))
            continue;
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", dir, de->d_name);
        struct stat st;
        if (stat(path, &st) != 0 || strlen(path) >= sizeof (*pe)->path)
            continue;
        int isdir = S_ISDIR(st.st_mode);
        if (!isdir && !is_doc_name(de->d_name))
            continue;
        if (isdir) {
            int found = 0;
            for (int i = 0; i < *pn; i++) {
                struct entry *o = &(*pe)[i];
                if (o->kind == E_DIR && strcmp(o->name, de->d_name) == 0) {
                    o->nbooks += count_pdfs(path);
                    if (sd) o->on_sd = 1; else o->on_int = 1;
                    found = 1;
                    break;
                }
            }
            if (found)
                continue;
        }
        if (*pn == *pcap) {
            struct entry *ne = realloc(*pe, *pcap * 2 * sizeof **pe);
            if (!ne)
                break;
            memset(ne + *pcap, 0, *pcap * sizeof **pe);
            *pe = ne;
            *pcap *= 2;
        }
        struct entry *e = &(*pe)[(*pn)++];
        e->kind = isdir ? E_DIR : E_PDF;
        snprintf(e->name, sizeof e->name, "%s", de->d_name);
        snprintf(e->path, sizeof e->path, "%s", path);
        if (a->lib_dir[0])
            snprintf(e->rel, sizeof e->rel, "%.250s/%.250s", a->lib_dir, de->d_name);
        else
            snprintf(e->rel, sizeof e->rel, "%s", de->d_name);
        e->size = st.st_size;
        e->sd = sd;
        if (isdir) {
            e->nbooks = count_pdfs(path);
            if (sd) e->on_sd = 1; else e->on_int = 1;
        }
    }
    closedir(d);
}

// Read the current folder from internal storage and SD card
static void lib_load(struct app *a)
{
    lib_free(a);
    a->selmode = 0;
    int cap = 16, n = 0;
    struct entry *e = calloc(cap, sizeof *e);

    // "Continue reading" (top folder only, if the book still exists)
    char last[512];
    read_str_file(LAST_FILE, last, sizeof last);
    struct stat st;
    if (!a->lib_dir[0] && last[0] && stat(last, &st) == 0) {
        e[n].kind = E_CONTINUE;
        snprintf(e[n].path, sizeof e[n].path, "%s", last);
        const char *b = strrchr(last, '/');
        snprintf(e[n].name, sizeof e[n].name, "%.255s", b ? b + 1 : last);
        e[n].sd = in_sd(last);
        n++;
    }

    lib_scan(a, &e, &n, &cap, lib_root, 0);
    if (sd_mounted())
        lib_scan(a, &e, &n, &cap, sd_root, 1);

    for (int i = 0; i < n; i++) {
        if (e[i].kind == E_DIR) {
            e[i].sd = e[i].on_sd && !e[i].on_int;
            continue;
        }
        e[i].pages = -1;
        e[i].last = load_last_page(e[i].path);
        e[i].opened = page_known(e[i].path);
        int rch, rfr;
        e[i].permille = -1;
        if (is_reflow_name(e[i].name) && !find_saved_reflow(e[i].path, &rch, &rfr, &e[i].permille))
            e[i].permille = -1;
        thumb_from_cache(&e[i]);
    }
    qsort(e, n, sizeof *e, name_cmp);
    a->ent = e;
    a->nent = n;
}

// Does the current folder still exist (internal or on the card)?
static int lib_dir_exists(struct app *a)
{
    if (!a->lib_dir[0])
        return 1;
    char p[768];
    struct stat st;
    snprintf(p, sizeof p, "%s/%s", lib_root, a->lib_dir);
    if (stat(p, &st) == 0)
        return 1;
    snprintf(p, sizeof p, "%s/%s", sd_root, a->lib_dir);
    return sd_mounted() && stat(p, &st) == 0;
}

// FNV-1a over path, size and mtime -> file name in the thumbnail cache
static uint64_t thumb_key(const char *path, const struct stat *st)
{
    uint64_t h = 1469598103934665603ULL;
    for (const char *p = path; *p; p++)
        h = (h ^ (uint8_t)*p) * 1099511628211ULL;
    h = (h ^ (uint64_t)st->st_size) * 1099511628211ULL;
    h = (h ^ (uint64_t)st->st_mtime) * 1099511628211ULL;
    return h;
}

static int thumb_path(const struct entry *e, char *cpath, size_t len)
{
    struct stat st;
    if (stat(e->path, &st) != 0)
        return 0;
    snprintf(cpath, len, "%s/%016llx", THUMB_DIR, (unsigned long long)thumb_key(e->path, &st));
    return 1;
}

// Load a thumbnail from the cache; 1 = found
static int thumb_from_cache(struct entry *e)
{
    char cpath[64];
    if (!thumb_path(e, cpath, sizeof cpath))
        return 0;
    FILE *f = fopen(cpath, "rb");
    if (f) {
        int hdr[4];
        if (fread(hdr, sizeof hdr, 1, f) == 1 && hdr[0] == 0x31545850 &&
            hdr[2] > 0 && hdr[2] <= TH_W && hdr[3] > 0 && hdr[3] <= TH_H) {
            uint32_t *px = malloc((size_t)hdr[2] * hdr[3] * 4);
            if (px && fread(px, 4, (size_t)hdr[2] * hdr[3], f) == (size_t)hdr[2] * hdr[3]) {
                e->pages = hdr[1];
                e->tw = hdr[2];
                e->th = hdr[3];
                e->thumb = px;
                e->thumb_tried = 1;
                fclose(f);
                return 1;
            }
            free(px);
        }
        fclose(f);
    }
    return 0;
}

// Get a thumbnail (and page count): from the cache or freshly rendered
static void thumb_make(struct app *a, struct entry *e)
{
    e->thumb_tried = 1;
    if (is_audio_name(e->name) || is_video_name(e->name))
        return;
    char cpath[64];
    if (!thumb_path(e, cpath, sizeof cpath) || thumb_from_cache(e))
        return;
    FILE *f;

    fz_context *ctx = a->ctx;
    fz_document *doc = NULL;
    fz_page *page = NULL;
    fz_pixmap *pix = NULL;
    fz_device *dev = NULL;
    uint32_t *px = NULL;
    fz_var(doc);
    fz_var(page);
    fz_var(pix);
    fz_var(dev);
    fz_var(px);
    fz_try(ctx) {
        doc = fz_open_document(ctx, e->path);
        if (fz_needs_password(ctx, doc))
            fz_throw(ctx, FZ_ERROR_GENERIC, "passwortgeschützt");
        e->pages = fz_count_pages(ctx, doc);
        page = fz_load_page(ctx, doc, 0);
        fz_rect b = fz_bound_page(ctx, page);
        float bw = b.x1 - b.x0, bh = b.y1 - b.y0;
        float s = fz_min(TH_W / bw, TH_H / bh);
        int w = (int)(bw * s), h = (int)(bh * s);
        if (w < 1) w = 1;
        if (h < 1) h = 1;
        px = malloc((size_t)w * h * 4);
        if (!px)
            fz_throw(ctx, FZ_ERROR_GENERIC, "kein Speicher");
        pix = fz_new_pixmap_with_data(ctx, fz_device_bgr(ctx), w, h, NULL, 1, w * 4, (unsigned char *)px);
        fz_clear_pixmap_with_value(ctx, pix, 0xFF);
        fz_matrix m = fz_pre_translate(fz_scale(s, s), -b.x0, -b.y0);
        dev = fz_new_draw_device(ctx, fz_identity, pix);
        fz_run_page(ctx, page, dev, m, NULL);
        fz_close_device(ctx, dev);
        e->tw = w;
        e->th = h;
    }
    fz_always(ctx) {
        fz_drop_device(ctx, dev);
        fz_drop_pixmap(ctx, pix);
        fz_drop_page(ctx, page);
        fz_drop_document(ctx, doc);
    }
    fz_catch(ctx) {
        log_msg("<4>pixi: Vorschau %s: %s\n", e->path, fz_caught_message(ctx));
        free(px);
        e->broken = 1;
        return;
    }
    e->thumb = px;

    char tmp[72];
    snprintf(tmp, sizeof tmp, "%s.tmp", cpath);
    f = fopen(tmp, "wb");
    if (f) {
        int hdr[4] = { 0x31545850, e->pages, e->tw, e->th };
        int ok = fwrite(hdr, sizeof hdr, 1, f) == 1 &&
                 fwrite(px, 4, (size_t)e->tw * e->th, f) == (size_t)e->tw * e->th;
        ok &= fclose(f) == 0;
        if (ok)
            rename(tmp, cpath);
        else
            unlink(tmp);
    }
}

static int lib_bottom(struct app *a);

static void lib_clamp_scroll(struct app *a)
{
    int max = a->nent * ROW_H - (lib_bottom(a) - HDR_H);
    if (max < 0) max = 0;
    if (a->lib_scroll > max) a->lib_scroll = max;
    if (a->lib_scroll < 0) a->lib_scroll = 0;
}

// First visible book without a thumbnail (-1 = none)
static int lib_missing_thumb(struct app *a)
{
    if (a->view != V_LIB || a->about)
        return -1;
    int first = a->lib_scroll / ROW_H, last = (a->lib_scroll + a->LH - HDR_H) / ROW_H;
    for (int i = first; i <= last && i < a->nent; i++)
        if ((a->ent[i].kind == E_PDF || a->ent[i].kind == E_CONTINUE) && !a->ent[i].thumb_tried &&
            !is_audio_name(a->ent[i].name) && !is_video_name(a->ent[i].name))
            return i;
    return -1;
}

// Draw an image (BGRA, w x h) at a logical position, clipped to clip_y0..clip_y1
static void ui_image(struct app *a, int x, int y, int w, int h, const uint32_t *px, int clip_y0, int clip_y1)
{
    for (int j = 0; j < h; j++) {
        int ly = y + j;
        if (ly < clip_y0 || ly >= clip_y1 || ly < 0 || ly >= a->LH)
            continue;
        for (int i = 0; i < w; i++) {
            int lx = x + i;
            if (lx < 0 || lx >= a->LW)
                continue;
            uint32_t *d = a->rot
                ? (uint32_t *)(a->fb->mem + (size_t)lx * a->fb->fix.line_length) + (a->W - 1 - ly)
                : (uint32_t *)(a->fb->mem + (size_t)ly * a->fb->fix.line_length) + lx;
            *d = px[(size_t)j * w + i];
        }
    }
}

// Rectangle clipped to the list area
static void list_rect(struct app *a, int x, int y, int w, int h, uint32_t c)
{
    if (y < HDR_H) { h -= HDR_H - y; y = HDR_H; }
    if (h > 0)
        ui_rect(a, x, y, w, h, c);
}

static void draw_folder_icon(struct app *a, int x, int y)
{
    uint32_t dark = fb_color(a->fb, 0xE0, 0xA8, 0x30), light = fb_color(a->fb, 0xF5, 0xC8, 0x50);
    list_rect(a, x, y + 30, 44, 16, dark);
    list_rect(a, x, y + 42, TH_W, 74, dark);
    list_rect(a, x, y + 52, TH_W, 64, light);
}

// Small SD card icon
static void draw_sd_icon(struct app *a, int x, int y, int w, int h)
{
    uint32_t body = fb_color(a->fb, 0x60, 0x68, 0x78), gold = fb_color(a->fb, 0xD8, 0xB0, 0x40);
    int cut = w / 3;
    for (int j = 0; j < h; j++)
        list_rect(a, x, y + j, w - (j < cut ? cut - j : 0), 1, body);
    for (int i = 0; i < 3; i++)
        list_rect(a, x + 3 + i * (w - 6) / 3 - (i == 2), y + 3, (w - 6) / 3 - 2, h / 4, gold);
}

static void draw_chevron(struct app *a, int x, int y, int h, uint32_t c)
{
    int w = h >= 36 ? 6 : 4;
    ui_line(a, x + h / 2, y, x, y + h / 2, w, c, 0, 0, a->LW, a->LH);
    ui_line(a, x, y + h / 2, x + h / 2, y + h, w, c, 0, 0, a->LW, a->LH);
}

// Header: [‹] title ...... [battery] [☀] [about]
static void lib_header_geom(struct app *a, int *sun_x, int *about_x)
{
    *about_x = a->LW - 30 - 80;
    *sun_x = *about_x - 16 - 80;
}

static int plus_x(struct app *a)
{
    int sun_x, about_x;
    lib_header_geom(a, &sun_x, &about_x);
    return sun_x - 16 - 80;
}

static void draw_sel_header(struct app *a);

static void draw_lib_header(struct app *a)
{
    if (a->selmode) {
        draw_sel_header(a);
        return;
    }
    ui_rect(a, 0, 0, a->LW, HDR_H, a->c_panel);
    ui_rect(a, 0, HDR_H - 3, a->LW, 3, a->c_blue);
    int sun_x, about_x;
    lib_header_geom(a, &sun_x, &about_x);
    ui_rect(a, about_x, 25, 80, 70, a->c_button);
    ui_disc(a, about_x + 40, 60, 18, a->c_white);
    draw_text(a, about_x + 40 - text_width(a, "i", 30) / 2, 71, 30, 0x3C4452, "i");
    ui_rect(a, sun_x, 25, 80, 70, a->qs ? a->c_blue : a->c_button);
    draw_gear(a, sun_x + 40, 60, 14, a->c_white, a->qs ? a->c_blue : a->c_button);
    int px = plus_x(a);
    ui_rect(a, px, 25, 80, 70, a->c_button);
    ui_rect(a, px + 40 - 15, 60 - 3, 30, 6, a->c_white);
    ui_rect(a, px + 40 - 3, 60 - 15, 6, 30, a->c_white);
    int bat_x = draw_battery_small(a, px - 24, 60);

    int tx = 30;
    char title[300];
    if (a->lib_dir[0]) {
        draw_chevron(a, 30, 38, 44, a->c_white);
        tx = 90;
        const char *b = strrchr(a->lib_dir, '/');
        fit_text(a, b ? b + 1 : a->lib_dir, title, sizeof title, 40, bat_x - 24 - tx);
    } else {
        fit_text(a, tr(S_LIBRARY), title, sizeof title, 40, bat_x - 24 - tx);
    }
    draw_text(a, tx, 76, 40, 0xFFFFFF, title);
}

// Quick settings below the header: brightness and language
static void draw_usb_icon(struct app *a, int cx, int cy, int s, uint32_t c);
static void icon_search(struct app *a, int cx, int cy, int r, uint32_t c, uint32_t bg);
#define QS_H 220
#define QS_BTN_X 30
// Row 2: four buttons [flags] [rotate] [search] [USB]
static int qs_bw(struct app *a) { return (a->LW - 2 * QS_BTN_X - 3 * 20) / 4; }
static int qs_bx(struct app *a, int i) { return QS_BTN_X + i * (qs_bw(a) + 20); }
static void draw_quick_settings(struct app *a)
{
    int y0 = HDR_H;
    ui_rect(a, 0, y0, a->LW, QS_H, a->c_panel);
    ui_rect(a, 0, y0 + QS_H - 2, a->LW, 2, a->c_blue);
    draw_sun(a, 58, y0 + 70, 10, a->c_white);
    draw_slider(a, y0 + 70, (a->brightness - 10) / 245.0f);
    int bw = qs_bw(a);
    draw_lang_button(a, qs_bx(a, 0), y0 + 125, bw, 70);
    draw_icon_button(a, qs_bx(a, 1), y0 + 125, bw, 70, 0);
    ui_rect(a, qs_bx(a, 2), y0 + 125, bw, 70, a->c_button);
    icon_search(a, qs_bx(a, 2) + bw / 2, y0 + 160, 13, a->c_white, a->c_button);
    ui_rect(a, qs_bx(a, 3), y0 + 125, bw, 70, a->c_button);
    draw_usb_icon(a, qs_bx(a, 3) + bw / 2, y0 + 160, 24, a->c_white);
}

// File type as a small coloured label; returns the x position after it
static int draw_type_pill(struct app *a, const char *name, int x, int baseline)
{
    size_t el = doc_ext_len(name);
    if (!el || baseline - 24 < HDR_H)
        return x;
    char t[8];
    size_t n = strlen(name);
    snprintf(t, sizeof t, "%s", name + n - el + 1);
    for (char *c = t; *c; c++) *c = toupper((unsigned char)*c);
    if (strcmp(t, "JPEG") == 0) snprintf(t, sizeof t, "JPG");
    uint32_t bg = strcmp(t, "PDF") == 0 ? fb_color(a->fb, 0xD9, 0x48, 0x3B)
                : strcmp(t, "CBZ") == 0 ? fb_color(a->fb, 0x8E, 0x5B, 0xC9)
                : strcmp(t, "EPUB") == 0 ? fb_color(a->fb, 0x2F, 0x80, 0xED)
                : strcmp(t, "TXT") == 0 ? fb_color(a->fb, 0x7F, 0x8C, 0x8D)
                : is_audio_name(name)   ? fb_color(a->fb, 0xE6, 0x7E, 0x22)
                : is_video_name(name)   ? fb_color(a->fb, 0x8E, 0x44, 0xAD)
                :                         fb_color(a->fb, 0x2E, 0x9E, 0x7A);
    int w = (int)text_width(a, t, 20) + 18;
    ui_rect(a, x, baseline - 24, w, 30, bg);
    draw_text(a, x + 9, baseline - 2, 20, 0xFFFFFF, t);
    return x + w + 12;
}

static void draw_note(struct app *a, int cx, int cy, int s, uint32_t c);
static void draw_play_tri(struct app *a, int cx, int cy, int s, uint32_t c);
static void fmt_time(char *out, size_t len, long ms);
static int audio_active(struct au_status *s);
static int open_entry(struct app *a, const char *path);

static void draw_lib_row(struct app *a, int i, int y)
{
    struct entry *e = &a->ent[i];
    int tx = 30 + TH_W + 30, maxw = a->LW - tx - 30;
    int sel_w = a->selmode && e->kind != E_CONTINUE ? 60 : 0;
    maxw -= sel_w;
    if (e->sd)
        maxw -= 44;
    char buf[300], name[300];

    if (a->selmode && e->selected)
        list_rect(a, 0, y, a->LW, ROW_H, fb_color(a->fb, 0xD6, 0xE6, 0xFA));
    else if (i == a->lib_hl)
        list_rect(a, 0, y, a->LW, ROW_H, a->c_light);
    else if (e->kind == E_CONTINUE)
        list_rect(a, 0, y, a->LW, ROW_H, fb_color(a->fb, 0xEA, 0xF2, 0xFC));

    // Icon / thumbnail
    int video = e->kind != E_DIR && is_video_name(e->name);
    int audio = e->kind != E_DIR && (is_audio_name(e->name) || video);
    if (e->kind == E_DIR) {
        draw_folder_icon(a, 30, y + 15);
    } else if (video) {
        list_rect(a, 30, y + 15 + (TH_H - TH_W) / 2, TH_W, TH_W, fb_color(a->fb, 0x8E, 0x44, 0xAD));
        if (y + 15 + TH_H / 2 - 30 >= HDR_H)
            draw_play_tri(a, 30 + TH_W / 2, y + 15 + TH_H / 2, 26, a->c_white);
    } else if (audio) {
        list_rect(a, 30, y + 15 + (TH_H - TH_W) / 2, TH_W, TH_W, fb_color(a->fb, 0xE6, 0x7E, 0x22));
        if (y + 15 + TH_H / 2 - 30 >= HDR_H)
            draw_note(a, 30 + TH_W / 2, y + 15 + TH_H / 2, 56, a->c_white);
    } else if (e->thumb) {
        int ix = 30 + (TH_W - e->tw) / 2, iy = y + 15 + (TH_H - e->th) / 2;
        list_rect(a, ix - 1, iy - 1, e->tw + 2, e->th + 2, a->c_grey);
        ui_image(a, ix, iy, e->tw, e->th, e->thumb, HDR_H, a->LH);
    } else {
        list_rect(a, 30, y + 15, TH_W, TH_H, a->c_light);
        if (e->broken && y + 100 > HDR_H)
            draw_text(a, 30 + TH_W / 2 - 8, y + 100, 44, 0xC03030, "!");
    }

    if (e->sd)
        draw_sd_icon(a, a->LW - 30 - 26 - sel_w, y + 26, 26, 34);
    if (sel_w && y + ROW_H / 2 - 22 >= HDR_H) {
        int cx = a->LW - 30 - 22, cy = y + ROW_H / 2;
        if (e->selected) {
            ui_disc(a, cx, cy, 20, a->c_blue);
            icon_line(a, cx - 10, cy, cx - 3, cy + 7, 4, a->c_white);
            icon_line(a, cx - 3, cy + 7, cx + 10, cy - 7, 4, a->c_white);
        } else {
            ui_disc(a, cx, cy, 20, a->c_grey);
            ui_disc(a, cx, cy, 17, a->c_white);
        }
    }
    if (y + 60 <= HDR_H + 10)
        goto line;

    // Title
    if (e->kind == E_PDF || e->kind == E_CONTINUE) {
        snprintf(buf, sizeof buf, "%s", e->name);
        size_t n = strlen(buf);
        (void)n;
        strip_doc_ext(buf);
    } else {
        snprintf(buf, sizeof buf, "%s", e->name);
    }
    int ty = y + 62;
    if (e->kind == E_CONTINUE) {
        draw_text(a, tx, y + 48, 24, 0x3080E0, tr(S_CONTINUE));
        ty = y + 88;
    }
    fit_text(a, buf, name, sizeof name, 32, maxw);
    draw_text(a, tx, ty, 32, 0x1A1A1A, name);

    // Subtitle and progress
    if (e->kind == E_DIR) {
        if (e->nbooks == 1)
            snprintf(buf, sizeof buf, "%s", tr(S_BOOK_1));
        else
            snprintf(buf, sizeof buf, tr(S_BOOKS_N), e->nbooks);
        draw_text(a, tx, y + 108, 26, 0x707070, buf);
    } else {
        int reflow = is_reflow_name(e->name);
        long ams = 0, alen = 0;
        struct au_status as;
        if (audio) {
            audio_status(&as);
            if (audio_active(&as) && strcmp(as.path, e->path) == 0) {
                ams = as.pos_ms;
                alen = as.len_ms;
            } else {
                find_saved_audio(e->path, &ams, &alen);
            }
        }
        if (audio) {
            char t1[20], t2[20];
            fmt_time(t1, sizeof t1, ams);
            fmt_time(t2, sizeof t2, alen);
            if (alen > 0)
                snprintf(buf, sizeof buf, "%s / %s", t1, t2);
            else
                snprintf(buf, sizeof buf, "%s", tr(S_NEW));
        } else if (e->broken)
            snprintf(buf, sizeof buf, "%s", tr(S_OPEN_ERR));
        else if (reflow && e->permille >= 0 && is_txt_name(e->name))
            buf[0] = 0;   // TXT files are mostly notes: no "% read"
        else if (reflow && e->permille >= 0)
            snprintf(buf, sizeof buf, tr(S_READ_PCT), (e->permille + 5) / 10);
        else if (reflow)
            snprintf(buf, sizeof buf, "%s", tr(S_NEW));
        else if (e->opened && e->pages > 0)
            snprintf(buf, sizeof buf, tr(S_PAGE_OF_LONG), e->last + 1, e->pages);
        else if (e->opened)
            snprintf(buf, sizeof buf, tr(S_PAGE_N), e->last + 1);
        else if (e->pages == 1)
            snprintf(buf, sizeof buf, "%s", tr(S_PAGE_1_NEW));
        else if (e->pages > 0)
            snprintf(buf, sizeof buf, tr(S_PAGES_NEW), e->pages);
        else
            snprintf(buf, sizeof buf, "%s", tr(S_NEW));
        int sy = e->kind == E_CONTINUE ? y + 128 : y + 108;
        int px = draw_type_pill(a, e->name, tx, sy);
        draw_text(a, px, sy, 26, e->broken ? 0xC03030 : 0x707070, buf);
        if (audio && alen > 0 && e->kind == E_PDF) {
            list_rect(a, tx, y + 130, maxw, 6, a->c_light);
            list_rect(a, tx, y + 130, (int)((long long)maxw * (ams < alen ? ams : alen) / alen), 6, a->c_blue);
        } else if (reflow && e->permille >= 0 && e->kind == E_PDF && !is_txt_name(e->name)) {
            list_rect(a, tx, y + 130, maxw, 6, a->c_light);
            list_rect(a, tx, y + 130, maxw * e->permille / 1000, 6, a->c_blue);
        } else if (!reflow && e->opened && e->pages > 1 && e->kind == E_PDF) {
            int bw = maxw;
            list_rect(a, tx, y + 130, bw, 6, a->c_light);
            list_rect(a, tx, y + 130, bw * e->last / (e->pages - 1), 6, a->c_blue);
        }
    }
line:
    list_rect(a, 30, y + ROW_H - 1, a->LW - 60, 1, a->c_light);
}

static void draw_sheet(struct app *a);

static void draw_mini_player(struct app *a);

static void draw_library(struct app *a)
{
    lib_clamp_scroll(a);
    ui_rect(a, 0, HDR_H, a->LW, a->LH - HDR_H, a->c_white);
    if (a->nent == 0) {
        int c = a->LH / 2;
        draw_centered(a, c - 40, 40, 0x1A1A1A, tr(S_EMPTY_LIB));
        draw_centered(a, c + 20, 26, 0x707070, tr(S_EMPTY_HINT1));
        draw_centered(a, c + 60, 24, 0x909090, tr(S_EMPTY_HINT2));
    }
    for (int i = 0; i < a->nent; i++) {
        int y = HDR_H + i * ROW_H - a->lib_scroll;
        if (y + ROW_H <= HDR_H || y >= a->LH)
            continue;
        draw_lib_row(a, i, y);
    }
    // Scroll indicator
    draw_mini_player(a);
    int total = a->nent * ROW_H, view = lib_bottom(a) - HDR_H;
    if (total > view) {
        int h = view * view / total, y = HDR_H + a->lib_scroll * (view - h) / (total - view);
        ui_rect(a, a->LW - 8, y, 5, h, a->c_grey);
    }
    if (a->toast[0]) {
        int w = (int)text_width(a, a->toast, 26) + 60;
        int ty = lib_bottom(a);
        ui_rect(a, (a->LW - w) / 2, ty - 130, w, 70, a->c_panel);
        draw_centered(a, ty - 86, 26, 0xFFFFFF, a->toast);
    }
    if (a->qs)
        draw_quick_settings(a);
    draw_lib_header(a);
    if (a->sheet)
        draw_sheet(a);
}

/* ---------- Open book / back to the library ---------- */

static int open_book(struct app *a, const char *path);
static void lib_load(struct app *a);
/* ---------- Audio UI (player, mini bar, volume) ---------- */

#define MINI_H    110
#define REPEAT_FILE "/data/pixi-repeat.txt"
static int au_repeat = -1;

static int repeat_on(void)
{
    if (au_repeat < 0) {
        au_repeat = 0;
        FILE *f = fopen(REPEAT_FILE, "r");
        if (f) {
            if (fscanf(f, "%d", &au_repeat) != 1) au_repeat = 0;
            fclose(f);
        }
    }
    return au_repeat;
}

// Repeat icon: loop of two arrows
static void draw_repeat(struct app *a, int cx, int cy, uint32_t c)
{
    int w = 46, h = 30, t = 4, x0 = cx - w / 2, y0 = cy - h / 2, x1 = x0 + w, y1 = y0 + h;
    ui_rect(a, x0, y0, w - 12, t, c);
    ui_rect(a, x0, y0, t, h * 6 / 10, c);
    ui_rect(a, x1 - t, y1 - h * 6 / 10, t, h * 6 / 10, c);
    ui_rect(a, x0 + 12, y1 - t, w - 12, t, c);
    for (int k = 0; k <= 8; k++) {
        ui_rect(a, x1 - 14 + k, y0 + t / 2 - (8 - k), 1, 2 * (8 - k) + 1, c);
        ui_rect(a, x0 + 14 - k, y1 - t / 2 - (8 - k) - 1, 1, 2 * (8 - k) + 1, c);
    }
}
#define VOL_SHOW_MS 1500

static void fmt_time(char *out, size_t len, long ms)
{
    long s = ms / 1000;
    if (s >= 3600)
        snprintf(out, len, "%ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
    else
        snprintf(out, len, "%ld:%02ld", s / 60, s % 60);
}

// Note icon: two beamed eighth notes (like ♫); s = height in px
static void note_head(struct app *a, float cx, float cy, float rx, float ry, uint32_t c)
{
    const float ang = -0.38f, ca = cosf(ang), sa = sinf(ang);
    int r = (int)ceilf(rx) + 1;
    for (int y = -r; y <= r; y++)
        for (int x = -r; x <= r; x++) {
            float u = (x * ca + y * sa) / rx, v = (-x * sa + y * ca) / ry;
            if (u * u + v * v <= 1.0f)
                ui_rect(a, (int)lroundf(cx) + x, (int)lroundf(cy) + y, 1, 1, c);
        }
}

static void draw_note(struct app *a, int cx, int cy, int s, uint32_t c)
{
    float rx = s * 0.16f, ry = s * 0.115f;
    float stem = s * 0.07f < 2 ? 2 : s * 0.07f;
    float beam = s * 0.15f;
    float hx1 = cx - s * 0.24f, hy1 = cy + s * 0.30f;
    float hx2 = cx + s * 0.26f, hy2 = cy + s * 0.20f;
    float top1 = cy - s * 0.38f, top2 = cy - s * 0.48f;
    note_head(a, hx1, hy1, rx, ry, c);
    note_head(a, hx2, hy2, rx, ry, c);
    float sx1 = hx1 + rx * 0.92f - stem, sx2 = hx2 + rx * 0.92f - stem;
    ui_rect(a, (int)lroundf(sx1), (int)lroundf(top1), (int)lroundf(stem), (int)lroundf(hy1 - top1 - ry * 0.3f), c);
    ui_rect(a, (int)lroundf(sx2), (int)lroundf(top2), (int)lroundf(stem), (int)lroundf(hy2 - top2 - ry * 0.3f), c);
    int x0 = (int)lroundf(sx1), x1 = (int)lroundf(sx2 + stem);
    for (int x = x0; x < x1; x++) {
        float t = (float)(x - x0) / (x1 - x0), yt = top1 + (top2 - top1) * t;
        ui_rect(a, x, (int)lroundf(yt), 1, (int)lroundf(beam), c);
    }
}

static void draw_play_tri(struct app *a, int cx, int cy, int s, uint32_t c)
{
    // Right-pointing triangle; its centroid is on cx so it looks centred in a circle
    int w = s * 17 / 10, x0 = cx - w / 3;
    for (int dy = -s; dy <= s; dy++)
        ui_rect(a, x0, cy + dy, (s - abs(dy)) * 17 / 10, 1, c);
}

static void draw_pause(struct app *a, int cx, int cy, int s, uint32_t c)
{
    ui_rect(a, cx - s * 2 / 3, cy - s, s / 2, 2 * s, c);
    ui_rect(a, cx + s / 6, cy - s, s / 2, 2 * s, c);
}

// Skip back/forward: two triangles; dir = -1 left, +1 right
static void draw_skip(struct app *a, int cx, int cy, int s, int dir, uint32_t c)
{
    for (int k = 0; k < 2; k++) {
        int bx = cx + dir * (k * s - s / 2);
        for (int dy = -s / 2; dy <= s / 2; dy++) {
            int w = s / 2 - abs(dy);
            if (dir > 0) ui_rect(a, bx - s / 2, cy + dy, w * 2, 1, c);
            else         ui_rect(a, bx + s / 2 - w * 2, cy + dy, w * 2, 1, c);
        }
    }
}

// Speaker with sound waves by volume (muted: cross)
static void draw_speaker(struct app *a, int cx, int cy, int s, int vol, uint32_t c, uint32_t bg)
{
    int arcs = vol <= 0 ? 0 : vol < 40 ? 1 : vol < 75 ? 2 : 3, ax = cx + s / 6;
    for (int k = arcs - 1; k >= 0; k--) {
        int r = s / 3 + 4 + k * s / 3;
        ui_disc(a, ax, cy, r, c);
        ui_disc(a, ax, cy, r - 4, bg);
    }
    if (arcs)
        ui_rect(a, cx - s - 2, cy - s - 4, ax - (cx - s - 2) + 2, 2 * s + 8, bg);
    ui_rect(a, cx - s, cy - s / 4, s / 2, s / 2, c);
    for (int dy = -s * 2 / 3; dy <= s * 2 / 3; dy++) {
        int len = (s * 2 / 3 - abs(dy)) * 3 / 4 + 4;
        if (abs(dy) <= s / 4) len = s / 2;
        if (len > s / 2) len = s / 2;
        ui_rect(a, cx - s / 2 + (s / 2 - len), cy + dy, len, 1, c);
    }
    if (!vol) {
        icon_line(a, cx + s / 4, cy - s / 4, cx + s * 3 / 4, cy + s / 4, 4, c);
        icon_line(a, cx + s / 4, cy + s / 4, cx + s * 3 / 4, cy - s / 4, 4, c);
    }
}

static void draw_headphones(struct app *a, int cx, int cy, int s, uint32_t c, uint32_t bg)
{
    ui_disc(a, cx, cy, s, c);
    ui_disc(a, cx, cy, s - 5, bg);
    ui_rect(a, cx - s - 1, cy, 2 * s + 3, s + 2, bg);
    ui_rect(a, cx - s, cy, s / 2, s * 3 / 4, c);
    ui_rect(a, cx + s - s / 2 + 1, cy, s / 2, s * 3 / 4, c);
}

static int audio_active(struct au_status *s)
{
    return s->state != A_STOP && s->path[0];
}

static int lib_bottom(struct app *a)
{
    struct au_status s;
    audio_status(&s);
    return a->LH - (audio_active(&s) ? MINI_H : 0);
}

// Title from a path: file name without extension
static void audio_title(const char *path, char *out, size_t len)
{
    const char *b = strrchr(path, '/');
    snprintf(out, len, "%s", b ? b + 1 : path);
    char *dot = strrchr(out, '.');
    if (dot && dot != out)
        *dot = 0;
}

// Mini bar at the bottom of the library: [note] title / time ...... [▶/❚❚]
static void draw_mini_player(struct app *a)
{
    struct au_status s;
    audio_status(&s);
    if (!audio_active(&s))
        return;
    int y = a->LH - MINI_H;
    ui_rect(a, 0, y, a->LW, MINI_H, a->c_panel);
    ui_rect(a, 0, y, a->LW, 4, a->c_light);
    if (s.len_ms > 0)
        ui_rect(a, 0, y, (int)((long long)a->LW * s.pos_ms / s.len_ms), 4, a->c_blue);
    draw_note(a, 60, y + MINI_H / 2 + 2, 52, a->c_white);
    char t[300], tt[300], tm[40], tl[20];
    audio_title(s.path, t, sizeof t);
    fit_text(a, t, tt, sizeof tt, 30, a->LW - 120 - 300);
    draw_text(a, 110, y + 48, 30, 0xFFFFFF, tt);
    fmt_time(tm, sizeof tm, s.pos_ms);
    fmt_time(tl, sizeof tl, s.len_ms);
    snprintf(tt, sizeof tt, "%s / %s", tm, tl);
    draw_text(a, 110, y + 88, 24, 0xB0B8C4, tt);
    int bx = a->LW - 145, by = y + MINI_H / 2 + 2;
    uint32_t dim = fb_color(a->fb, 0x80, 0x88, 0x98);
    draw_repeat(a, a->LW - 245, by, repeat_on() ? a->c_blue : dim);
    int xx = a->LW - 50;
    icon_line(a, xx - 13, by - 13, xx + 13, by + 13, 4, a->c_white);
    icon_line(a, xx - 13, by + 13, xx + 13, by - 13, 4, a->c_white);
    ui_disc(a, bx, by, 38, a->c_blue);
    if (s.state == A_PLAY)
        draw_pause(a, bx, by, 15, a->c_white);
    else
        draw_play_tri(a, bx, by, 16, a->c_white);
}

/* Player view */

struct pl_geom { int art, art_y, title_y, bar_y, bar_x0, bar_x1, ctl_y, vol_y; };

static void pl_geom(struct app *a, struct pl_geom *g)
{
    int art = a->LH - 680;
    if (art > 420) art = 420;
    if (art < 0) art = 0;
    g->art = art;
    g->art_y = HDR_H + 40;
    int y = g->art_y + art + 50;
    g->title_y = y + 40;
    g->bar_y = y + 140;
    g->bar_x0 = 60;
    g->bar_x1 = a->LW - 60;
    g->ctl_y = y + 290;
    g->vol_y = y + 425;
}

static void draw_player(struct app *a)
{
    struct au_status s;
    audio_status(&s);
    struct pl_geom g;
    pl_geom(a, &g);
    ui_rect(a, 0, 0, a->LW, a->LH, a->c_white);

    // Header: < Library
    ui_rect(a, 0, 0, a->LW, HDR_H, a->c_panel);
    ui_rect(a, 0, HDR_H - 3, a->LW, 3, a->c_blue);
    draw_chevron(a, 30, 38, 44, a->c_white);
    int bat_x = draw_battery_small(a, a->LW - 30, 60);
    char t[300], tt[300];
    fit_text(a, tr(S_LIBRARY), tt, sizeof tt, 40, bat_x - 24 - 90);
    draw_text(a, 90, 76, 40, 0xFFFFFF, tt);

    // "Cover": coloured square with a note
    if (g.art >= 80) {
        int ax = (a->LW - g.art) / 2;
        ui_rect(a, ax, g.art_y, g.art, g.art, fb_color(a->fb, 0xE6, 0x7E, 0x22));
        draw_note(a, a->LW / 2, g.art_y + g.art / 2, g.art / 2, a->c_white);
    }
    const char *p = s.path[0] ? s.path : a->pl_path;
    audio_title(p, t, sizeof t);
    fit_text(a, t, tt, sizeof tt, 40, a->LW - 80);
    draw_centered(a, g.title_y, 40, 0x1A1A1A, tt);
    const char *b = strrchr(p, '/');
    draw_type_pill(a, b ? b + 1 : p, a->LW / 2 - 40, g.title_y + 50);

    // Progress (while dragging: target position)
    long pos = a->pl_drag == 1 ? a->pl_seek_ms : s.pos_ms, len = s.len_ms;
    int kx = g.bar_x0 + (len > 0 ? (int)((long long)(g.bar_x1 - g.bar_x0) * pos / len) : 0);
    ui_rect(a, g.bar_x0, g.bar_y - 4, g.bar_x1 - g.bar_x0, 8, a->c_light);
    ui_rect(a, g.bar_x0, g.bar_y - 4, kx - g.bar_x0, 8, a->c_blue);
    ui_disc(a, kx, g.bar_y, a->pl_drag == 1 ? 20 : 14, a->c_blue);
    char tm[40];
    fmt_time(tm, sizeof tm, pos);
    draw_text(a, g.bar_x0, g.bar_y + 50, 26, 0x707070, tm);
    fmt_time(tm, sizeof tm, len);
    draw_text(a, g.bar_x1 - text_width(a, tm, 26), g.bar_y + 50, 26, 0x707070, tm);

    // Buttons: 5 s back, play/pause, 5 s forward
    int cx = a->LW / 2;
    ui_disc(a, cx, g.ctl_y, 70, a->c_blue);
    if (s.state == A_PLAY)
        draw_pause(a, cx, g.ctl_y, 26, a->c_white);
    else
        draw_play_tri(a, cx, g.ctl_y, 28, a->c_white);
    uint32_t dark = fb_color(a->fb, 0x3C, 0x44, 0x52);
    draw_skip(a, cx - 200, g.ctl_y, 30, -1, dark);
    draw_skip(a, cx + 200, g.ctl_y, 30, 1, dark);

    // Volume; the icon shows the output (headphones or speaker)
    if (s.out == OUT_HP)
        draw_headphones(a, 58, g.vol_y, 22, dark, a->c_white);
    else
        draw_speaker(a, 62, g.vol_y, 30, s.volume, dark, a->c_white);
    int x0 = SLIDER_X0, x1 = slider_x1(a), vx = x0 + (x1 - x0) * s.volume / 100;
    ui_rect(a, x0, g.vol_y - 4, x1 - x0, 8, a->c_light);
    ui_rect(a, x0, g.vol_y - 4, vx - x0, 8, a->c_blue);
    ui_disc(a, vx, g.vol_y, a->pl_drag == 2 ? 20 : 14, a->c_blue);
}

// Volume overlay after pressing the volume keys (drawn on top)
static void draw_volume_overlay(struct app *a)
{
    struct au_status s;
    audio_status(&s);
    int w = 460, h = 90, x = (a->LW - w) / 2, y = HDR_H + 30;
    ui_rect(a, x, y, w, h, a->c_panel);
    draw_speaker(a, x + 50, y + h / 2, 26, s.volume, a->c_white, a->c_panel);
    ui_rect(a, x + 100, y + h / 2 - 4, w - 140, 8, a->c_button);
    ui_rect(a, x + 100, y + h / 2 - 4, (w - 140) * s.volume / 100, 8, a->c_blue);
}

static void draw_shot_overlay(struct app *a)
{
    const char *s = tr(a->shot_ok ? S_SHOT_SAVED : S_SHOT_FAILED);
    int w = (int)text_width(a, s, 26) + 60, h = 70, x = (a->LW - w) / 2, y = HDR_H + 30;
    ui_rect(a, x, y, w, h, a->c_panel);
    draw_centered(a, y + 44, 26, 0xFFFFFF, s);
}

static void save_audio_pos(const char *path, long ms, long len);

static void open_player(struct app *a, const char *path_in, int autoplay)
{
    char path[512];
    snprintf(path, sizeof path, "%s", path_in);
    struct au_status s;
    audio_status(&s);
    snprintf(a->pl_path, sizeof a->pl_path, "%s", path);
    if (strcmp(s.path, path) != 0 || !audio_active(&s)) {
        if (audio_active(&s))
            save_audio_pos(s.path, s.pos_ms, s.len_ms);
        long ms = 0, len = 0;
        find_saved_audio(path, &ms, &len);
        if (len > 0 && ms >= len - 2000)
            ms = 0;
        audio_cmd(autoplay ? AC_PLAY : AC_LOAD, path, ms);
    }
    a->view = V_PLAYER;
    a->pl_drag = 0;
    a->menu = a->numpad = 0;
    a->qs = 0;
    a->sheet = SH_NONE;
}

static void open_video(struct app *a, const char *path_in);

// Open a file from library/search: audio in the player, everything else in the reader
static int open_entry(struct app *a, const char *path)
{
    if (is_audio_name(path)) {
        open_player(a, path, 0);
        return 1;
    }
    if (is_video_name(path)) {
        if (!video_started)
            return 0;
        open_video(a, path);
        return 1;
    }
    return open_book(a, path);
}

static void player_tap_buttons(struct app *a, int x, int y)
{
    struct pl_geom g;
    pl_geom(a, &g);
    struct au_status s;
    audio_status(&s);
    int cx = a->LW / 2;
    if (abs(y - g.ctl_y) < 90) {
        if (abs(x - cx) < 90) {
            if (s.state == A_STOP && a->pl_path[0])
                open_player(a, a->pl_path, 1);
            else
                audio_cmd(AC_TOGGLE, NULL, 0);
            if (s.state == A_PLAY)
                save_audio_pos(s.path, s.pos_ms, s.len_ms);
        } else if (abs(x - (cx - 200)) < 90 && (s.state != A_STOP || a->pl_path[0])) {
            long t = s.pos_ms > 5000 ? s.pos_ms - 5000 : 0;
            if (s.state == A_STOP)
                audio_cmd(AC_LOAD, a->pl_path, t);
            else
                audio_cmd(AC_SEEK, NULL, t);
        } else if (abs(x - (cx + 200)) < 90 && s.state != A_STOP) {
            long t = s.pos_ms + 5000;
            if (s.len_ms > 0 && t > s.len_ms - 500) t = s.len_ms - 500;
            audio_cmd(AC_SEEK, NULL, t);
        }
    }
}

static long pl_ms_at(struct app *a, int x)
{
    struct pl_geom g;
    pl_geom(a, &g);
    struct au_status s;
    audio_status(&s);
    float f = (float)(x - g.bar_x0) / (g.bar_x1 - g.bar_x0);
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    return (long)(f * s.len_ms);
}

static void player_down(struct app *a, int x, int y)
{
    struct pl_geom g;
    pl_geom(a, &g);
    a->down_x = x;
    a->down_y = y;
    a->tap_pending = 1;
    a->pl_drag = 0;
    struct au_status s;
    audio_status(&s);
    if (abs(y - g.bar_y) < 45 && s.len_ms > 0 && (s.state != A_STOP || a->pl_path[0])) {
        a->pl_drag = 1;
        a->pl_seek_ms = pl_ms_at(a, x);
        compose(a);
    } else if (abs(y - g.vol_y) < 45 && x >= SLIDER_X0 - 40) {
        a->pl_drag = 2;
        int v = (x - SLIDER_X0) * 100 / (slider_x1(a) - SLIDER_X0);
        audio_set_volume(v);
        compose(a);
    }
}

static int player_move(struct app *a, int x, int y)
{
    (void)y;
    if (a->pl_drag == 1) {
        long ms = pl_ms_at(a, x);
        if (labs(ms - a->pl_seek_ms) < 500)
            return 0;
        a->pl_seek_ms = ms;
        return 1;
    }
    if (a->pl_drag == 2) {
        int v = (x - SLIDER_X0) * 100 / (slider_x1(a) - SLIDER_X0);
        struct au_status s;
        audio_status(&s);
        if (v < 0) v = 0;
        if (v > 100) v = 100;
        if (v == s.volume)
            return 0;
        audio_set_volume(v);
        return 1;
    }
    return 0;
}

static void go_library(struct app *a);

static void player_up(struct app *a)
{
    int drag = a->pl_drag;
    a->pl_drag = 0;
    if (drag == 1) {
        struct au_status s;
        audio_status(&s);
        if (s.state == A_STOP)
            audio_cmd(AC_LOAD, a->pl_path, a->pl_seek_ms);
        else
            audio_cmd(AC_SEEK, NULL, a->pl_seek_ms);
        compose(a);
        return;
    }
    if (drag == 2) {
        struct au_status s;
        audio_status(&s);
        write_int_file(VOL_FILE, s.volume);
        compose(a);
        return;
    }
    if (!a->tap_pending)
        return;
    a->tap_pending = 0;
    int x = a->down_x, y = a->down_y;
    if (y < HDR_H) {
        if (x < 400) {
            struct au_status s;
            audio_status(&s);
            if (audio_active(&s))
                save_audio_pos(s.path, s.pos_ms, s.len_ms);
            go_library(a);
            return;
        }
        compose(a);
        return;
    }
    player_tap_buttons(a, x, y);
    compose(a);
}

/* ---------- Video UI ---------- */

#define VO_HIDE_MS 3000
#define VO_TOP     110
#define VO_BOT     150

static void vo_show(struct app *a)
{
    a->vo_on = 1;
    a->vo_until = now_ms() + VO_HIDE_MS;
}

static void open_video(struct app *a, const char *path_in)
{
    char path[512];
    snprintf(path, sizeof path, "%s", path_in);
    struct au_status s;
    audio_status(&s);
    if (audio_active(&s))
        save_audio_pos(s.path, s.pos_ms, s.len_ms);
    long ms = 0, len = 0;
    find_saved_audio(path, &ms, &len);
    if (len > 0 && ms >= len - 2000)
        ms = 0;
    snprintf(a->pl_path, sizeof a->pl_path, "%s", path);
    vid.rot = a->rot;
    audio_cmd(AC_LOAD, path, ms);
    vid_cmd(VC_OPEN, path, ms);
    a->view = V_VIDEO;
    a->pl_drag = 0;
    a->menu = a->numpad = 0;
    a->qs = 0;
    a->sheet = SH_NONE;
    vo_show(a);
}

static void close_video(struct app *a)
{
    struct au_status s;
    audio_status(&s);
    if (s.path[0])
        save_audio_pos(s.path, s.state == A_STOP && s.ended ? s.len_ms : s.pos_ms, s.len_ms);
    audio_cmd(AC_STOP, NULL, 0);
    vid_cmd(VC_STOP, NULL, 0);
    go_library(a);
}

struct vo_geom { int bar_y, bar_x0, bar_x1, play_x, play_y, rot_x, back_x, fwd_x; };

static void vo_geom(struct app *a, struct vo_geom *g)
{
    g->back_x = 55;
    g->play_x = 155;
    g->fwd_x = 255;
    g->play_y = a->LH - VO_BOT / 2 - 5;
    g->bar_x0 = 330;
    g->bar_x1 = a->LW - 60;
    g->bar_y = a->LH - VO_BOT / 2 - 25;
    g->rot_x = a->LW - 60;
}

static void draw_video(struct app *a)
{
    pthread_mutex_lock(&vid.m);
    if (vid.have_frame) {
        const uint32_t *src = vid.buf[vid.front];
        for (int y = 0; y < a->H; y++)
            memcpy(a->fb->mem + (size_t)y * a->fb->fix.line_length, src + (size_t)y * a->W, (size_t)a->W * 4);
    } else {
        ui_rect(a, 0, 0, a->LW, a->LH, fb_color(a->fb, 0, 0, 0));
    }
    pthread_mutex_unlock(&vid.m);
    if (!a->vo_on)
        return;
    struct au_status s;
    audio_status(&s);
    struct vo_geom g;
    vo_geom(a, &g);
    uint32_t black = fb_color(a->fb, 0, 0, 0);
    // Top: back, title, rotate
    ui_blend(a, 0, 0, a->LW, VO_TOP, black, 150);
    draw_chevron(a, 30, 33, 44, a->c_white);
    char t[300], tt[300];
    audio_title(a->pl_path, t, sizeof t);
    fit_text(a, t, tt, sizeof tt, 34, g.rot_x - 50 - 90);
    draw_text(a, 90, 68, 34, 0xFFFFFF, tt);
    draw_rotate_icon(a, g.rot_x, VO_TOP / 2, a->c_white);
    // Bottom: play/pause, progress, times
    ui_blend(a, 0, a->LH - VO_BOT, a->LW, VO_BOT, black, 150);
    ui_disc(a, g.play_x, g.play_y, 46, a->c_blue);
    if (s.state == A_PLAY)
        draw_pause(a, g.play_x, g.play_y, 18, a->c_white);
    else
        draw_play_tri(a, g.play_x, g.play_y, 20, a->c_white);
    draw_skip(a, g.back_x, g.play_y, 24, -1, a->c_white);
    draw_skip(a, g.fwd_x, g.play_y, 24, 1, a->c_white);
    long pos = a->pl_drag == 1 ? a->pl_seek_ms : s.pos_ms, len = s.len_ms;
    int kx = g.bar_x0 + (len > 0 ? (int)((long long)(g.bar_x1 - g.bar_x0) * (pos < len ? pos : len) / len) : 0);
    ui_rect(a, g.bar_x0, g.bar_y - 4, g.bar_x1 - g.bar_x0, 8, fb_color(a->fb, 0x80, 0x80, 0x80));
    ui_rect(a, g.bar_x0, g.bar_y - 4, kx - g.bar_x0, 8, a->c_blue);
    ui_disc(a, kx, g.bar_y, a->pl_drag == 1 ? 20 : 14, a->c_blue);
    char tm[40];
    fmt_time(tm, sizeof tm, pos);
    draw_text(a, g.bar_x0, g.bar_y + 55, 26, 0xFFFFFF, tm);
    fmt_time(tm, sizeof tm, len);
    draw_text(a, g.bar_x1 - text_width(a, tm, 26), g.bar_y + 55, 26, 0xFFFFFF, tm);
}

static long vo_ms_at(struct app *a, int x)
{
    struct vo_geom g;
    vo_geom(a, &g);
    struct au_status s;
    audio_status(&s);
    float f = (float)(x - g.bar_x0) / (g.bar_x1 - g.bar_x0);
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    return (long)(f * s.len_ms);
}

static void video_down(struct app *a, int x, int y)
{
    a->down_x = x;
    a->down_y = y;
    a->tap_pending = 1;
    a->pl_drag = 0;
    struct vo_geom g;
    vo_geom(a, &g);
    struct au_status s;
    audio_status(&s);
    if (a->vo_on && abs(y - g.bar_y) < 50 && x >= g.bar_x0 - 30 && s.len_ms > 0) {
        a->pl_drag = 1;
        a->pl_seek_ms = vo_ms_at(a, x);
        a->vo_until = now_ms() + VO_HIDE_MS;
        compose(a);
    }
}

static int video_move(struct app *a, int x, int y)
{
    (void)y;
    if (a->pl_drag != 1)
        return 0;
    long ms = vo_ms_at(a, x);
    if (labs(ms - a->pl_seek_ms) < 500)
        return 0;
    a->pl_seek_ms = ms;
    a->vo_until = now_ms() + VO_HIDE_MS;
    return 1;
}

static void video_seek(struct app *a, long ms)
{
    struct au_status s;
    audio_status(&s);
    if (s.state == A_STOP) {
        audio_cmd(AC_LOAD, a->pl_path, ms);
    } else {
        audio_cmd(AC_SEEK, NULL, ms);
    }
    vid_cmd(VC_SEEK, NULL, ms);
}

static void video_up(struct app *a)
{
    if (a->pl_drag == 1) {
        a->pl_drag = 0;
        video_seek(a, a->pl_seek_ms);
        compose(a);
        return;
    }
    if (!a->tap_pending)
        return;
    a->tap_pending = 0;
    int x = a->down_x, y = a->down_y;
    if (!a->vo_on) {
        vo_show(a);
        compose(a);
        return;
    }
    struct vo_geom g;
    vo_geom(a, &g);
    struct au_status s;
    audio_status(&s);
    if (y < VO_TOP) {
        if (x < 300) {
            close_video(a);
            return;
        }
        if (x > g.rot_x - 60) {
            toggle_rotation(a);
            vid.rot = a->rot;
            vid_cmd(VC_GEOM, NULL, 0);
            vo_show(a);
            compose(a);
            return;
        }
    } else if (y >= a->LH - VO_BOT) {
        if (abs(x - g.back_x) < 48 || abs(x - g.fwd_x) < 48) {
            long t = s.pos_ms + (abs(x - g.fwd_x) < 48 ? 5000 : -5000);
            if (t < 0) t = 0;
            if (s.len_ms > 0 && t > s.len_ms - 500) t = s.len_ms - 500;
            video_seek(a, t);
            vo_show(a);
            compose(a);
            return;
        }
        if (abs(x - g.play_x) < 50) {
            if (s.state == A_STOP) {
                audio_cmd(AC_PLAY, a->pl_path, 0);
                vid_cmd(VC_SEEK, NULL, 0);
            } else {
                audio_cmd(AC_TOGGLE, NULL, 0);
                if (s.state == A_PLAY)
                    save_audio_pos(s.path, s.pos_ms, s.len_ms);
            }
            vo_show(a);
            compose(a);
            return;
        }
        a->vo_until = now_ms() + VO_HIDE_MS;
        compose(a);
        return;
    }
    a->vo_on = 0;
    compose(a);
}

// From the main loop: auto-hide the controls, save the position
static void video_tick(struct app *a)
{
    if (a->view != V_VIDEO)
        return;
    struct au_status s;
    audio_status(&s);
    if (a->vo_on && s.state == A_PLAY && !a->pl_drag && now_ms() > a->vo_until) {
        a->vo_on = 0;
        if (!a->screen_off)
            compose(a);
    }
    if (a->vo_was_playing && s.state == A_STOP && !a->vo_on) {
        vo_show(a);
        if (!a->screen_off)
            compose(a);
    }
    a->vo_was_playing = s.state == A_PLAY;
}

/* ---------- Voice memo UI ---------- */

// Microphone icon
static void draw_mic(struct app *a, int cx, int cy, int s, uint32_t c, uint32_t bg)
{
    int w = s * 4 / 10, h = s * 6 / 10, top = cy - s / 2;
    ui_disc(a, cx, top + w / 2, w / 2, c);
    ui_rect(a, cx - w / 2, top + w / 2, w, h - w, c);
    ui_disc(a, cx, top + h - w / 2, w / 2, c);
    int r = w / 2 + s / 9, by = top + h - w / 2, t = s / 18 > 2 ? s / 18 : 2;
    ui_disc(a, cx, by, r + t, c);
    ui_disc(a, cx, by, r, bg);
    ui_rect(a, cx - r - t - 1, by - r - t - 1, 2 * (r + t) + 3, r + t + 1, bg);
    ui_disc(a, cx, top + w / 2, w / 2, c);
    ui_rect(a, cx - w / 2, top + w / 2, w, h - w, c);
    ui_disc(a, cx, top + h - w / 2, w / 2, c);
    ui_rect(a, cx - t / 2, by + r, t, s / 8, c);
    ui_rect(a, cx - s / 5, by + r + s / 8, 2 * (s / 5), t, c);
}

static void join(char *out, size_t len, const char *base, const char *rel, const char *name);
static int mkdir_p(const char *path);
static int name_exists_anywhere(const char *rel, const char *name);

// Next free number: "Sprachmemo 1.wav", "Sprachmemo 2.wav" … (the clock is wrong without network)
static void start_memo(struct app *a)
{
    struct au_status s;
    audio_status(&s);
    if (audio_active(&s)) {
        save_audio_pos(s.path, s.pos_ms, s.len_ms);
        audio_stop_wait();
    }
    char dir[1024], fn[300], path[1400];
    join(dir, sizeof dir, new_root(), a->lib_dir, NULL);
    mkdir_p(dir);
    for (int i = 1; i < 10000; i++) {
        snprintf(fn, sizeof fn, "%s %d.wav", tr(S_MEMO), i);
        if (!name_exists_anywhere(a->lib_dir, fn))
            break;
    }
    snprintf(path, sizeof path, "%s/%s", dir, fn);
    a->sheet = SH_NONE;
    if (strlen(path) >= sizeof rec.path || !rec_start(path)) {
        snprintf(a->toast, sizeof a->toast, "%s", tr(S_FAILED));
        compose(a);
        return;
    }
    a->view = V_REC;
    compose(a);
}

static void rec_buttons(struct app *a, int *cy, int *xdel, int *xstop)
{
    *cy = a->LH * 2 / 3 + 40;
    *xdel = a->LW / 2 - 170;
    *xstop = a->LW / 2 + 60;
}

static void draw_recorder(struct app *a)
{
    ui_rect(a, 0, 0, a->LW, a->LH, a->c_white);
    ui_rect(a, 0, 0, a->LW, HDR_H, a->c_panel);
    ui_rect(a, 0, HDR_H - 3, a->LW, 3, a->c_blue);
    draw_text(a, 30, 76, 40, 0xFFFFFF, tr(S_MEMO));
    draw_battery_small(a, a->LW - 30, 60);
    pthread_mutex_lock(&rec.m);
    long ms = rec.ms;
    int running = rec.running;
    pthread_mutex_unlock(&rec.m);
    uint32_t red = fb_color(a->fb, 0xE0, 0x3C, 0x31), dark = fb_color(a->fb, 0x3C, 0x44, 0x52);
    int my = HDR_H + (a->LH - HDR_H) / 4;
    ui_disc(a, a->LW / 2, my, 110, running && (ms / 500) % 2 ? red : fb_color(a->fb, 0xF2, 0xB8, 0xB4));
    draw_mic(a, a->LW / 2, my + 5, 120, a->c_white, running && (ms / 500) % 2 ? red : fb_color(a->fb, 0xF2, 0xB8, 0xB4));
    char t[40];
    fmt_time(t, sizeof t, ms);
    draw_centered(a, my + 230, 72, 0x1A1A1A, t);
    // Buttons: discard (X), stop + save (square)
    int cy, xdel, xstop;
    rec_buttons(a, &cy, &xdel, &xstop);
    ui_disc(a, xdel, cy, 55, a->c_light);
    icon_line(a, xdel - 18, cy - 18, xdel + 18, cy + 18, 6, dark);
    icon_line(a, xdel - 18, cy + 18, xdel + 18, cy - 18, 6, dark);
    ui_disc(a, xstop, cy, 80, red);
    ui_rect(a, xstop - 28, cy - 28, 56, 56, a->c_white);
}

static void rec_finish(struct app *a, int cancel)
{
    rec_stop(cancel);
    a->view = V_LIB;
    a->lib_hl = -1;
    lib_load(a);
    if (!cancel)
        snprintf(a->toast, sizeof a->toast, "%s", tr(S_SAVED));
    compose(a);
}

static void rec_down(struct app *a, int x, int y)
{
    a->down_x = x;
    a->down_y = y;
    a->tap_pending = 1;
}

static void rec_up(struct app *a)
{
    if (!a->tap_pending)
        return;
    a->tap_pending = 0;
    int cy, xdel, xstop, x = a->down_x, y = a->down_y;
    rec_buttons(a, &cy, &xdel, &xstop);
    if (abs(y - cy) < 100) {
        if (abs(x - xstop) < 100) {
            rec_finish(a, 0);
            return;
        }
        if (abs(x - xdel) < 80) {
            rec_finish(a, 1);
            return;
        }
    }
}

// Volume keys (hardware): +/- 5 %
static void volume_key(struct app *a, int up)
{
    struct au_status s;
    audio_status(&s);
    audio_set_volume(s.volume + (up ? 5 : -5));
    a->vol_until = now_ms() + VOL_SHOW_MS;
    a->vol_dirty = 1;
}

// Next audio track in the same folder (sorted by name); 0 = none
static int audio_next_in_dir(const char *path, char *out, size_t len, int wrap)
{
    char dir[512];
    snprintf(dir, sizeof dir, "%s", path);
    char *sl = strrchr(dir, '/');
    if (!sl)
        return 0;
    *sl = 0;
    const char *cur = path + (sl - dir) + 1;
    DIR *d = opendir(dir);
    if (!d)
        return 0;
    struct dirent *de;
    char best[256] = "", first[256] = "";
    while ((de = readdir(d))) {
        if (is_hidden_name(de->d_name) || !is_audio_name(de->d_name))
            continue;
        if (name_order(de->d_name, cur) > 0 && (!best[0] || name_order(de->d_name, best) < 0))
            snprintf(best, sizeof best, "%s", de->d_name);
        if (!first[0] || name_order(de->d_name, first) < 0)
            snprintf(first, sizeof first, "%s", de->d_name);
    }
    closedir(d);
    if (!best[0] && wrap)
        snprintf(best, sizeof best, "%s", first);
    if (!best[0])
        return 0;
    if (strlen(dir) + strlen(best) + 2 > len)
        return 0;
    strcpy(out, dir);
    strcat(out, "/");
    strcat(out, best);
    return 1;
}

// From the main loop: end of track, save the position regularly, refresh the display
static void audio_tick(struct app *a)
{
    struct au_status s;
    audio_status(&s);
    long t = now_ms();
    if (s.failed) {
        audio_clear_flags();
        snprintf(a->toast, sizeof a->toast, "%s", tr(S_OPEN_ERR));
        if (a->view == V_VIDEO)
            close_video(a);
        else if (a->view == V_PLAYER)
            go_library(a);
        else
            compose(a);
        return;
    }
    if (s.ended) {
        audio_clear_flags();
        save_audio_pos(s.path, s.len_ms, s.len_ms);
        char next[512];
        // Next track only when the player is not open (mini bar, while reading);
        // with the player open it stops at the end of the track
        if (a->view != V_PLAYER && a->view != V_VIDEO && !is_video_name(s.path) && audio_next_in_dir(s.path, next, sizeof next, repeat_on())) {
            snprintf(a->pl_path, sizeof a->pl_path, "%s", next);
            long ms = 0, len = 0;
            find_saved_audio(next, &ms, &len);
            if (len > 0 && ms >= len - 2000)
                ms = 0;
            audio_cmd(AC_PLAY, next, ms);
        }
        if (a->view == V_LIB)
            lib_load(a);
        if (!a->screen_off)
            compose(a);
        return;
    }
    if (s.state == A_PLAY && t - a->au_saved > 10000) {
        a->au_saved = t;
        save_audio_pos(s.path, s.pos_ms, s.len_ms);
    }
}

static void close_book(struct app *a)
{
    if (!a->doc)
        return;
    fz_drop_display_list(a->ctx, a->dlist);
    a->dlist = NULL;
    fz_drop_document(a->ctx, a->doc);
    a->doc = NULL;
}

/* ---------- Reflowed books (EPUB, TXT) ---------- */
//
// MuPDF lays the text out on a "paper size" matching the screen. The page count
// changes with font size and orientation, so the reading position is kept as a bookmark.

static long long reflow_bookmark(const struct app *a)
{
    if (!a->doc || !a->reflow)
        return 0;
    long long bm = 0;
    fz_try(a->ctx) {
        fz_location loc = fz_location_from_page_number(a->ctx, a->doc, a->page);
        bm = (long long)fz_make_bookmark(a->ctx, a->doc, loc);
    }
    fz_catch(a->ctx)
        bm = 0;
    return bm;
}

// Position as chapter + fraction of the chapter (survives reboot and re-layout)
static void reflow_pos(const struct app *a, int *chapter, int *frac)
{
    *chapter = 0;
    *frac = 0;
    fz_try(a->ctx) {
        fz_location loc = fz_location_from_page_number(a->ctx, a->doc, a->page);
        int n = fz_count_chapter_pages(a->ctx, a->doc, loc.chapter);
        *chapter = loc.chapter;
        *frac = n > 0 ? loc.page * 10000 / n : 0;
    }
    fz_catch(a->ctx) {}
}

// bm != 0: bookmark from this session (exact); otherwise chapter/fraction (chapter >= 0)
static void reflow_layout(struct app *a, long long bm, int chapter, int frac)
{
    fz_context *ctx = a->ctx;
    float w = a->LW / REFLOW_SCALE, h = (a->LH - BAR_H) / REFLOW_SCALE;
    fz_drop_display_list(ctx, a->dlist);
    a->dlist = NULL;
    a->dlist_page = -1;
    fz_try(ctx) {
        fz_layout_document(ctx, a->doc, w, h, a->em10 / 10.0f);
        a->pages = fz_count_pages(ctx, a->doc);
        a->page = 0;
        if (bm) {
            fz_location loc = fz_lookup_bookmark(ctx, a->doc, (fz_bookmark)bm);
            a->page = fz_page_number_from_location(ctx, a->doc, loc);
        } else if (chapter >= 0 && chapter < fz_count_chapters(ctx, a->doc)) {
            int n = fz_count_chapter_pages(ctx, a->doc, chapter);
            int p = (int)((long long)frac * n / 10000);
            if (p >= n) p = n - 1;
            if (p < 0) p = 0;
            a->page = fz_page_number_from_location(ctx, a->doc, fz_make_location(chapter, p));
        }
    }
    fz_catch(ctx)
        log_msg("<3>pixi: Umbruch: %s\n", fz_caught_message(ctx));
    if (a->page < 0 || a->page >= a->pages)
        a->page = 0;
}

// Re-layout (font size/orientation changed), keep the reading position
static void reflow_relayout(struct app *a)
{
    ui_rect(a, a->LW - 40, 10, 30, 30, a->c_orange);
    fb_show(a->fb);
    long long bm = reflow_bookmark(a);
    reflow_layout(a, bm, -1, 0);
    a->scroll = 0;
    a->zoom = 1;
    render_page(a, 0);
    save_last_page(a);
}

static int open_book(struct app *a, const char *path)
{
    close_book(a);
    fz_context *ctx = a->ctx;
    fz_document *doc = NULL;
    int pages = 0;
    fz_var(doc);
    fz_try(ctx) {
        doc = fz_open_document(ctx, path);
        if (fz_needs_password(ctx, doc))
            fz_throw(ctx, FZ_ERROR_GENERIC, "passwortgeschützt");
        pages = fz_count_pages(ctx, doc);
        if (pages <= 0)
            fz_throw(ctx, FZ_ERROR_GENERIC, "keine Seiten");
    }
    fz_catch(ctx) {
        log_msg("<3>pixi: %s: %s\n", path, fz_caught_message(ctx));
        fz_drop_document(ctx, doc);
        return 0;
    }
    a->doc = doc;
    a->pages = pages;
    snprintf(a->path, sizeof a->path, "%s", path);
    a->reflow = fz_is_document_reflowable(ctx, doc);
    if (a->reflow) {
        int ch = -1, frac = 0, pm = 0;
        if (!find_saved_reflow(path, &ch, &frac, &pm))
            ch = -1;
        reflow_layout(a, 0, ch, frac);
    } else {
        a->page = load_last_page(path);
    }
    if (a->page < 0 || a->page >= a->pages)
        a->page = 0;
    a->scroll = 0;
    a->zoom = 1;
    a->menu = a->numpad = 0;
    a->tap_waiting = 0;
    a->view = V_READER;
    render_page(a, 1);
    save_last_page(a);
    write_str_file(LAST_FILE, path);
    log_msg("<6>pixi: %s, %d Seiten, Seite %d\n", path, a->pages, a->page + 1);
    return 1;
}

static void go_library(struct app *a)
{
    close_book(a);
    a->view = V_LIB;
    a->menu = a->numpad = 0;
    a->zoom = 1;
    a->drag = DRAG_NONE;
    a->tap_waiting = 0;
    a->lib_hl = -1;
    a->qs = 0;
    a->sheet = SH_NONE;
    if (!lib_dir_exists(a))
        a->lib_dir[0] = 0;
    lib_load(a);
    compose(a);
}

// Card inserted or removed? (every 2 s from the main loop)

static void sd_poll(struct app *a)
{
    if (sd_fake || usb_active)
        return;
    if (sd_name[0]) {
        char path[64];
        snprintf(path, sizeof path, "/sys/block/%s", sd_name);
        if (access(path, F_OK) == 0)
            return;
        log_msg("<6>pixi: SD-Karte entfernt\n");
        int was_reading = (a->view == V_READER && in_sd(a->path)) || a->view == V_PLAYER || a->view == V_VIDEO;
        if (a->view == V_VIDEO)
            vid_cmd(VC_STOP, NULL, 0);
        {
            struct au_status as;
            audio_status(&as);
            if (audio_active(&as) && in_sd(as.path))
                audio_stop_wait();
        }
        sd_name[0] = 0;
        umount2(SD_MOUNT, MNT_DETACH);
        if (a->view == V_LIB || was_reading) {
            if (!lib_dir_exists(a)) {
                a->lib_dir[0] = 0;
                a->lib_scroll = 0;
            }
            if (was_reading)
                close_book(a);
            a->about = 0;
            go_library(a);
            snprintf(a->toast, sizeof a->toast, "%s", tr(S_SD_REMOVED));
            compose(a);
        }
        return;
    }
    if (sd_mount() && a->view == V_LIB) {
        lib_load(a);
        if (!a->about && !a->tap_pending)
            compose(a);
    }
}

/* ===================================================================== */
/*  Library management: create, rename, move and delete folders         */
/*  with on-screen keyboard and confirmation                            */
/* ===================================================================== */
//
// Books stay on their storage (internal or SD) when moved; a missing target folder
// is created there, so moving is just a rename().

#define LONG_MS   550
#define KREP_DELAY 450
#define KREP_EVERY  70
#define CARD_ROW  96

static int sel_count(struct app *a);

static void join(char *out, size_t len, const char *base, const char *rel, const char *name)
{
    snprintf(out, len, "%s%s%s%s%s", base, rel[0] ? "/" : "", rel, name ? "/" : "", name ? name : "");
}

static int mkdir_p(const char *path)
{
    char tmp[1024];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++)
        if (*p == '/') {
            *p = 0;
            mkdir(tmp, 0775);
            *p = '/';
        }
    return mkdir(tmp, 0775) == 0 || errno == EEXIST ? 0 : -1;
}

static int rm_rf(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0)
        return errno == ENOENT ? 0 : -1;
    if (!S_ISDIR(st.st_mode))
        return unlink(path);
    DIR *d = opendir(path);
    if (!d)
        return -1;
    struct dirent *de;
    int rc = 0;
    while ((de = readdir(d))) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        char sub[1024];
        snprintf(sub, sizeof sub, "%s/%s", path, de->d_name);
        if (rm_rf(sub) != 0)
            rc = -1;
    }
    closedir(d);
    return rmdir(path) == 0 ? rc : -1;
}

// Folder renamed: carry over all saved pages inside it
static void pages_rename_prefix(const char *from, const char *to)
{
    size_t n = strlen(from);
    FILE *f = fopen(PAGES_FILE, "r");
    if (f) {
        char *buf = NULL;
        size_t len = 0;
        FILE *mem = open_memstream(&buf, &len);
        char line[700], p[40], saved[600];
        while (fgets(line, sizeof line, f)) {
            if (split_line(line, p, sizeof p, saved, sizeof saved) && strncmp(saved, from, n) == 0 && saved[n] == '/')
                fprintf(mem, "%s %s%s\n", p, to, saved + n);
            else
                fputs(line, mem);
        }
        fclose(mem);
        fclose(f);
        FILE *o = fopen(PAGES_FILE ".tmp", "w");
        if (o) {
            fwrite(buf, 1, len, o);
            fflush(o);
            fsync(fileno(o));
            fclose(o);
            rename(PAGES_FILE ".tmp", PAGES_FILE);
        }
        free(buf);
    }
    char last[512], nl[1600];
    read_str_file(LAST_FILE, last, sizeof last);
    if (strncmp(last, from, n) == 0 && last[n] == '/') {
        snprintf(nl, sizeof nl, "%s%s", to, last + n);
        write_str_file(LAST_FILE, nl);
    }
}

static void fail_toast(struct app *a)
{
    snprintf(a->toast, sizeof a->toast, tr(S_FAILED), strerror(errno));
}

/* ---------- Moving between internal storage and SD card ---------- */
//
// rename() cannot cross file systems, so a move to the card copies first and
// deletes the original only after everything was copied.

static int mv_copy_file(const char *from, const char *to)
{
    static char buf[256 * 1024];
    int in = open(from, O_RDONLY);
    if (in < 0)
        return -1;
    struct stat st;
    int out = fstat(in, &st) == 0 ? open(to, O_WRONLY | O_CREAT | O_EXCL, 0644) : -1;
    if (out < 0) {
        close(in);
        return -1;
    }
    int rc = 0;
    ssize_t n;
    while ((n = read(in, buf, sizeof buf)) > 0) {
        for (char *p = buf; n > 0; ) {
            ssize_t w = write(out, p, (size_t)n);
            if (w <= 0) {
                rc = -1;
                break;
            }
            p += w;
            n -= w;
        }
        if (rc)
            break;
    }
    if (n < 0)
        rc = -1;
    if (rc == 0) {
        struct timespec ts[2] = { st.st_atim, st.st_mtim };   // keep the file date
        futimens(out, ts);
        if (fsync(out) != 0)
            rc = -1;
    }
    if (close(out) != 0)
        rc = -1;
    close(in);
    if (rc)
        unlink(to);
    return rc;
}

static int mv_copy_tree(const char *from, const char *to)
{
    struct stat st;
    if (stat(from, &st) != 0)
        return -1;
    if (!S_ISDIR(st.st_mode))
        return mv_copy_file(from, to);
    if (mkdir(to, 0775) != 0)
        return -1;
    DIR *d = opendir(from);
    if (!d)
        return -1;
    struct dirent *de;
    int rc = 0;
    while (rc == 0 && (de = readdir(d))) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        char f[1024], t[1024];
        snprintf(f, sizeof f, "%s/%s", from, de->d_name);
        snprintf(t, sizeof t, "%s/%s", to, de->d_name);
        rc = mv_copy_tree(f, t);
    }
    closedir(d);
    return rc;
}

// Move a file or folder to a name that does not exist yet
static int move_path(const char *from, const char *to)
{
    struct stat st;
    if (lstat(to, &st) == 0) {
        errno = EEXIST;
        return -1;
    }
    if (rename(from, to) == 0)
        return 0;
    if (errno != EXDEV)
        return -1;
    if (mv_copy_tree(from, to) != 0) {
        int e = errno;
        rm_rf(to);   // only the half-finished copy, the original stays
        errno = e;
        return -1;
    }
    return rm_rf(from);
}

// Move the contents of `from` into the existing folder `to`. Names that exist in
// both stay where they are and are counted as conflicts.
static int merge_dir(const char *from, const char *to, int *conflicts)
{
    // Read all names first, the folder changes while moving
    char (*names)[256] = NULL;
    int n = 0, cap = 0, rc = 0;
    DIR *d = opendir(from);
    if (!d)
        return -1;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0 || strlen(de->d_name) >= 256)
            continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 32;
            names = realloc(names, cap * sizeof *names);
        }
        snprintf(names[n++], 256, "%s", de->d_name);
    }
    closedir(d);
    for (int i = 0; i < n; i++) {
        char f[1024], t[1024];
        struct stat sf, stt;
        snprintf(f, sizeof f, "%s/%s", from, names[i]);
        snprintf(t, sizeof t, "%s/%s", to, names[i]);
        if (stat(f, &sf) != 0)
            continue;
        if (stat(t, &stt) != 0) {
            if (move_path(f, t) != 0)
                rc = -1;
            else if (S_ISDIR(sf.st_mode))
                pages_rename_prefix(f, t);
            else
                pages_rename(f, t);
        } else if (S_ISDIR(sf.st_mode) && S_ISDIR(stt.st_mode)) {
            if (merge_dir(f, t, conflicts) != 0)
                rc = -1;
        } else {
            (*conflicts)++;
        }
    }
    free(names);
    rmdir(from);   // only succeeds if nothing was left behind
    return rc;
}

/* ===================================================================== */
/*  USB storage: SD card as a drive on the PC                           */
/* ===================================================================== */
//
// The Android kernel has a USB gadget driver (android_usb) that Android's init
// normally configures via sysfs. Here it is switched to "mass_storage" with the SD
// card as its block device. While the PC has the card, the tablet must not mount it
// -> unmount first. When the PC ejects the drive, the "lun" file becomes empty.

#ifndef USB_DIR
#define USB_DIR "/sys/class/android_usb/android0"
#endif

static char usb_lun[160];
static int usb_seen_config;

static int sysfs_write(const char *path, const char *val)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0)
        return -1;
    int ok = write(fd, val, strlen(val)) >= 0;
    close(fd);
    return ok ? 0 : -1;
}

static int usb_find_lun(void)
{
    const char *cands[] = {
        USB_DIR "/f_mass_storage/lun/file",
        USB_DIR "/f_mass_storage/lun0/file",
        "/sys/devices/platform/mt_usb/musb-hdrc.0/gadget/lun0/file",
        "/sys/devices/platform/mt_usb/gadget/lun0/file",
    };
    for (unsigned i = 0; i < sizeof cands / sizeof cands[0]; i++)
        if (access(cands[i], W_OK) == 0) {
            snprintf(usb_lun, sizeof usb_lun, "%s", cands[i]);
            return 1;
        }
    return 0;
}

static void usb_state(char *out, size_t len)
{
    read_str_file(USB_DIR "/state", out, len);
}

static int usb_start(struct app *a)
{
    if (!sd_name[0]) {
        snprintf(a->toast, sizeof a->toast, "%s", tr(S_USB_NOSD));
        return 0;
    }
    {
        struct au_status as;
        audio_status(&as);
        if (audio_active(&as) && in_sd(as.path)) {
            save_audio_pos(as.path, as.pos_ms, as.len_ms);
            audio_stop_wait();
        }
    }
    if (!usb_find_lun() || access(USB_DIR "/enable", W_OK) != 0) {
        log_msg("<3>pixi: kein android_usb mass_storage in sysfs\n");
        snprintf(a->toast, sizeof a->toast, "%s", tr(S_USB_FAIL));
        return 0;
    }
    sync();
    if (umount(SD_MOUNT) != 0) {
        fail_toast(a);
        return 0;
    }
    sysfs_write(USB_DIR "/enable", "0");
    sysfs_write(USB_DIR "/idVendor", "1bbb");
    sysfs_write(USB_DIR "/idProduct", "f003");
    sysfs_write(USB_DIR "/iManufacturer", "Fabian Saad");
    sysfs_write(USB_DIR "/iProduct", "Pixi Reader");
    sysfs_write(USB_DIR "/iSerial", "PIXIREADER01");
    if (sysfs_write(USB_DIR "/functions", "mass_storage") != 0 ||
        sysfs_write(usb_lun, "/dev/block/sdcard") != 0 ||
        sysfs_write(USB_DIR "/enable", "1") != 0) {
        log_msg("<3>pixi: USB-Speicher einschalten fehlgeschlagen (%s)\n", strerror(errno));
        snprintf(a->toast, sizeof a->toast, "%s", tr(S_USB_FAIL));
        sysfs_write(usb_lun, "");
        sysfs_write(USB_DIR "/enable", "0");
        sd_name[0] = 0;
        sd_mount();
        return 0;
    }
    usb_active = 1;
    usb_seen_config = 0;
    log_msg("<6>pixi: USB-Speicher an (%s)\n", usb_lun);
    return 1;
}

static void usb_stop(struct app *a)
{
    if (!usb_active)
        return;
    sysfs_write(usb_lun, "");
    sysfs_write(USB_DIR "/enable", "0");
    usb_active = 0;
    sd_name[0] = 0;
    sd_mount();
    log_msg("<6>pixi: USB-Speicher aus\n");
    a->sheet = SH_NONE;
    lib_load(a);
    lib_clamp_scroll(a);
    compose(a);
}

// Every second from the main loop: has the PC ejected? state changed?
static void usb_poll(struct app *a)
{
    if (!usb_active)
        return;
    char lun[160], st[32];
    read_str_file(usb_lun, lun, sizeof lun);
    usb_state(st, sizeof st);
    if (strcmp(st, "CONFIGURED") == 0)
        usb_seen_config = 1;
    if (!lun[0]) {
        usb_stop(a);
        return;
    }
    if (strcmp(st, a->usb_last_state) != 0) {
        snprintf(a->usb_last_state, sizeof a->usb_last_state, "%s", st);
        compose(a);
    }
}

// USB icon (trident)
static void draw_usb_icon(struct app *a, int cx, int cy, int s, uint32_t c)
{
    int t = s / 8 > 2 ? s / 8 : 2;
    ui_rect(a, cx - t / 2, cy - s + s / 3, t, 2 * s - s / 3 - s / 4, c);
    for (int j = 0; j < s / 3; j++)
        ui_rect(a, cx - j * 2 / 3, cy - s + j, 2 * (j * 2 / 3) + 1, 1, c);
    ui_disc(a, cx, cy + s - s / 4, s / 4, c);
    icon_line(a, cx, cy + s / 4, cx - s / 2, cy - s / 8, t, c);
    icon_line(a, cx - s / 2, cy - s / 8, cx - s / 2, cy - s / 3, t, c);
    ui_disc(a, cx - s / 2, cy - s / 3 - s / 8, s / 7, c);
    icon_line(a, cx, cy + s / 2 - s / 8, cx + s / 2, cy + s / 8, t, c);
    icon_line(a, cx + s / 2, cy + s / 8, cx + s / 2, cy - s / 10, t, c);
    ui_rect(a, cx + s / 2 - s / 7, cy - s / 10 - s / 4, 2 * s / 7, 2 * s / 7, c);
}

static void draw_usb_screen(struct app *a)
{
    ui_rect(a, 0, 0, a->LW, a->LH, a->c_panel);
    int cy = a->LH / 2 - (a->rot ? 120 : 200);
    draw_usb_icon(a, a->LW / 2, cy, 80, a->c_white);
    char st[32];
    usb_state(st, sizeof st);
    int conf = strcmp(st, "CONFIGURED") == 0;
    draw_centered(a, cy + 170, 40, 0xFFFFFF, tr(S_USB_TITLE));
    draw_centered(a, cy + 225, 26, conf ? 0x80D090 : 0xB0B0B0, tr(conf ? S_USB_ON : S_USB_WAIT));
    draw_centered(a, cy + 265, 24, 0x909090, tr(S_USB_HINT));
    int bw = 300;
    ui_rect(a, (a->LW - bw) / 2, cy + 310, bw, 80, a->c_blue);
    float tw = text_width(a, tr(S_DONE), 32);
    draw_text(a, (a->LW - tw) / 2, cy + 362, 32, 0xFFFFFF, tr(S_DONE));
}

static void usb_tap(struct app *a, int x, int y)
{
    int cy = a->LH / 2 - (a->rot ? 120 : 200), bw = 300;
    if (x >= (a->LW - bw) / 2 - 20 && x < (a->LW + bw) / 2 + 20 && y >= cy + 290 && y < cy + 410)
        usb_stop(a);
}

/* ---------- Actions ---------- */

static int name_exists_anywhere(const char *rel, const char *name)
{
    char p[1024];
    struct stat st;
    join(p, sizeof p, lib_root, rel, name);
    if (stat(p, &st) == 0)
        return 1;
    if (!sd_mounted())
        return 0;
    join(p, sizeof p, sd_root, rel, name);
    return stat(p, &st) == 0;
}

static void do_new_folder(struct app *a, const char *name)
{
    if (name_exists_anywhere(a->lib_dir, name)) {
        snprintf(a->toast, sizeof a->toast, "%s", tr(S_EXISTS));
        return;
    }
    char p[1024];
    join(p, sizeof p, new_root(), a->lib_dir, name);
    if (mkdir_p(p) != 0)
        fail_toast(a);
}

/* ---------- Screenshot (power + volume up) ---------- */
//
// Saves the screen as "Screenshot N.png" in the library folder "Screenshots".
// In landscape the picture is turned upright (1280x800).

#define SHOT_DIR     "Screenshots"
#define SHOT_SHOW_MS 1500
#define SHOT_WAIT_MS 150   // volume up waits this long in case power follows

static int shot_save(struct app *a)
{
    fz_context *ctx = a->ctx;
    struct fb *f = a->fb;
    char dir[1024], fn[64], path[1100], tmp[1200];
    join(dir, sizeof dir, new_root(), SHOT_DIR, NULL);
    if (mkdir_p(dir) != 0)
        return 0;
    snprintf(fn, sizeof fn, "Screenshot 1.png");
    for (int i = 2; name_exists_anywhere(SHOT_DIR, fn) && i < 100000; i++)
        snprintf(fn, sizeof fn, "Screenshot %d.png", i);
    snprintf(path, sizeof path, "%s/%s", dir, fn);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);

    int ok = 0;
    fz_pixmap *pix = NULL;
    fz_var(pix);
    fz_try(ctx) {
        pix = fz_new_pixmap(ctx, fz_device_rgb(ctx), a->LW, a->LH, NULL, 0);
        unsigned char *s = fz_pixmap_samples(ctx, pix);
        ptrdiff_t stride = fz_pixmap_stride(ctx, pix);
        const struct fb_var_screeninfo *v = &f->var;
        for (int y = 0; y < a->LH; y++) {
            unsigned char *d = s + (size_t)y * stride;
            for (int x = 0; x < a->LW; x++) {
                // Logical (x, y) -> physical pixel, the same mapping as ui_rect()
                int px = a->rot ? a->W - 1 - y : x;
                int py = a->rot ? x : y;
                uint32_t p = *(const uint32_t *)(f->mem + (size_t)py * f->fix.line_length + (size_t)px * 4);
                *d++ = (uint8_t)(p >> v->red.offset);
                *d++ = (uint8_t)(p >> v->green.offset);
                *d++ = (uint8_t)(p >> v->blue.offset);
            }
        }
        // Write to a temporary name first, so a power cut never leaves half a PNG
        fz_save_pixmap_as_png(ctx, pix, tmp);
        ok = 1;
    }
    fz_always(ctx)
        fz_drop_pixmap(ctx, pix);
    fz_catch(ctx) {
        log_msg("<3>pixi: Screenshot: %s\n", fz_caught_message(ctx));
    }
    if (ok && rename(tmp, path) != 0)
        ok = 0;
    if (!ok)
        unlink(tmp);
    sync();
    return ok;
}

static void screenshot(struct app *a)
{
    // Redraw without volume bar or old note, they should not be in the picture
    a->vol_until = 0;
    a->shot_until = 0;
    compose(a);
    a->shot_ok = shot_save(a);
    a->shot_until = now_ms() + SHOT_SHOW_MS;
    if (a->shot_ok && a->view == V_LIB && !a->sheet && !a->selmode)
        lib_load(a);
    compose(a);
}

static void do_rename(struct app *a, const char *name)
{
    struct entry *e = &a->sel;
    if (e->kind == E_DIR) {
        char parent[512];
        snprintf(parent, sizeof parent, "%s", e->rel);
        char *s = strrchr(parent, '/');
        if (s) *s = 0; else parent[0] = 0;
        if (strcmp(name, e->name) == 0)
            return;
        if (name_exists_anywhere(parent, name)) {
            snprintf(a->toast, sizeof a->toast, "%s", tr(S_EXISTS));
            return;
        }
        const char *bases[2] = { lib_root, sd_mounted() ? sd_root : NULL };
        for (int i = 0; i < 2; i++) {
            if (!bases[i])
                continue;
            char from[1024], to[1024];
            join(from, sizeof from, bases[i], e->rel, NULL);
            join(to, sizeof to, bases[i], parent, name);
            struct stat st;
            if (stat(from, &st) != 0)
                continue;
            if (rename(from, to) != 0) {
                fail_toast(a);
                return;
            }
            pages_rename_prefix(from, to);
        }
        return;
    }
    char dir[512], to[1024];
    snprintf(dir, sizeof dir, "%s", e->path);
    char *s = strrchr(dir, '/');
    if (s) *s = 0;
    size_t n = strlen(e->name);
    size_t el = doc_ext_len(e->name);
    const char *ext = el ? e->name + n - el : ".pdf";
    snprintf(to, sizeof to, "%s/%s%s", dir, name, ext);
    if (strcmp(to, e->path) == 0)
        return;
    struct stat st;
    if (stat(to, &st) == 0) {
        snprintf(a->toast, sizeof a->toast, "%s", tr(S_EXISTS));
        return;
    }
    if (rename(e->path, to) != 0) {
        fail_toast(a);
        return;
    }
    pages_rename(e->path, to);
}

static void delete_entry(struct app *a, struct entry *e)
{
    if (e->kind == E_DIR) {
        const char *bases[2] = { lib_root, sd_mounted() ? sd_root : NULL };
        for (int i = 0; i < 2; i++) {
            if (!bases[i])
                continue;
            char p[1024];
            join(p, sizeof p, bases[i], e->rel, NULL);
            if (rm_rf(p) != 0) {
                fail_toast(a);
                return;
            }
        }
        return;
    }
    if (unlink(e->path) != 0)
        fail_toast(a);
}

// Move one entry into a->mv_rel, onto the card if there is one (new_root())
static int move_entry(struct app *a, struct entry *e)
{
    struct stat st;
    char dest[1024], to[1300];
    join(dest, sizeof dest, new_root(), a->mv_rel, NULL);
    snprintf(to, sizeof to, "%s/%s", dest, e->name);
    if (e->kind == E_DIR) {
        // A library folder can have two halves (internal and SD) with the same name
        const char *bases[2] = { lib_root, sd_mounted() ? sd_root : NULL };
        char half[2][1024];
        int to_is_half = 0, conflicts = 0;
        for (int i = 0; i < 2; i++) {
            half[i][0] = 0;
            if (bases[i])
                join(half[i], sizeof half[i], bases[i], e->rel, NULL);
            if (half[i][0] && strcmp(half[i], to) == 0)
                to_is_half = 1;
        }
        if (stat(to, &st) == 0 && !to_is_half) {
            snprintf(a->toast, sizeof a->toast, "%s", tr(S_EXISTS));
            return -1;
        }
        if (mkdir_p(dest) != 0) {
            fail_toast(a);
            return -1;
        }
        for (int i = 0; i < 2; i++) {
            if (!half[i][0] || stat(half[i], &st) != 0 || strcmp(half[i], to) == 0)
                continue;
            if (stat(to, &st) == 0) {
                if (merge_dir(half[i], to, &conflicts) != 0) {
                    fail_toast(a);
                    return -1;
                }
            } else if (move_path(half[i], to) != 0) {
                fail_toast(a);
                return -1;
            } else {
                pages_rename_prefix(half[i], to);
            }
        }
        if (conflicts)
            snprintf(a->toast, sizeof a->toast, "%s", tr(S_EXISTS));
        return 0;
    }
    if (strcmp(to, e->path) == 0)
        return 0;
    if (stat(to, &st) == 0) {
        snprintf(a->toast, sizeof a->toast, "%s", tr(S_EXISTS));
        return -1;
    }
    if (mkdir_p(dest) != 0 || move_path(e->path, to) != 0) {
        fail_toast(a);
        return -1;
    }
    pages_rename(e->path, to);
    return 0;
}

// "Move here": the folder changes, or internal entries can go onto the card
static int move_useful(struct app *a)
{
    if (strcmp(a->mv_rel, a->lib_dir) != 0)
        return 1;
    if (new_root() == lib_root)
        return 0;
    for (int i = 0; i < a->nent; i++) {
        struct entry *e = &a->ent[i];
        if (!e->selected || e->kind == E_CONTINUE)
            continue;
        if (e->kind == E_DIR) {
            char p[1024];
            struct stat st;
            join(p, sizeof p, lib_root, e->rel, NULL);
            if (stat(p, &st) == 0)
                return 1;
        } else if (!e->sd) {
            return 1;
        }
    }
    return 0;
}

static void do_move_selected(struct app *a)
{
    if (!move_useful(a))
        return;
    // Copying videos onto the card takes a moment
    int w = (int)text_width(a, tr(S_MOVING), 28) + 80, h = 90;
    ui_rect(a, (a->LW - w) / 2, (a->LH - h) / 2, w, h, a->c_panel);
    draw_centered(a, a->LH / 2 + 10, 28, 0xFFFFFF, tr(S_MOVING));
    fb_show(a->fb);
    for (int i = 0; i < a->nent; i++)
        if (a->ent[i].selected && a->ent[i].kind != E_CONTINUE)
            move_entry(a, &a->ent[i]);
    sync();
}

static void do_delete_selected(struct app *a)
{
    for (int i = 0; i < a->nent; i++)
        if (a->ent[i].selected && a->ent[i].kind != E_CONTINUE)
            delete_entry(a, &a->ent[i]);
}

static void sheet_close(struct app *a, int reload)
{
    a->sheet = SH_NONE;
    a->kb_hl = -1;
    if (reload) {
        a->selmode = 0;
        sync();
        lib_load(a);
        lib_clamp_scroll(a);
    }
    compose(a);
}

/* ---------- Target folder picker for moving ---------- */

static int mv_cmp(const void *pa, const void *pb)
{
    return name_order(pa, pb);
}

static void mv_load(struct app *a)
{
    a->mv_n = 0;
    a->mv_scroll = 0;
    const char *bases[2] = { lib_root, sd_mounted() ? sd_root : NULL };
    for (int b = 0; b < 2; b++) {
        if (!bases[b])
            continue;
        char dir[1024];
        join(dir, sizeof dir, bases[b], a->mv_rel, NULL);
        DIR *d = opendir(dir);
        struct dirent *de;
        while (d && (de = readdir(d)) && a->mv_n < MV_MAX) {
            if (is_hidden_name(de->d_name) || (b == 1 && !a->mv_rel[0] && sd_hidden(de->d_name)))
                continue;
            char p[1280];
            struct stat st;
            snprintf(p, sizeof p, "%s/%s", dir, de->d_name);
            if (stat(p, &st) != 0 || !S_ISDIR(st.st_mode))
                continue;
            int dup = 0;
            for (int i = 0; i < a->mv_n; i++)
                if (strcmp(a->mv_names[i], de->d_name) == 0)
                    dup = 1;
            if (strcmp(a->mv_rel, a->lib_dir) == 0)
                for (int i = 0; i < a->nent; i++)
                    if (a->ent[i].selected && a->ent[i].kind == E_DIR &&
                        strcmp(a->ent[i].name, de->d_name) == 0)
                        dup = 1;
            if (!dup)
                snprintf(a->mv_names[a->mv_n++], sizeof a->mv_names[0], "%s", de->d_name);
        }
        if (d)
            closedir(d);
    }
    qsort(a->mv_names, a->mv_n, sizeof a->mv_names[0], mv_cmp);
}

#define MV_ROW 110
static int mv_bar_y(struct app *a) { return a->LH - 120; }

static void draw_move(struct app *a)
{
    ui_rect(a, 0, 0, a->LW, a->LH, a->c_white);
    int top = HDR_H, bottom = mv_bar_y(a);
    for (int i = 0; i < a->mv_n; i++) {
        int y = top + i * MV_ROW - a->mv_scroll;
        if (y + MV_ROW <= top || y >= bottom)
            continue;
        if (i == a->mv_hl)
            list_rect(a, 0, y, a->LW, MV_ROW, a->c_light);
        uint32_t dark = fb_color(a->fb, 0xE0, 0xA8, 0x30), light = fb_color(a->fb, 0xF5, 0xC8, 0x50);
        list_rect(a, 30, y + 30, 30, 10, dark);
        list_rect(a, 30, y + 37, 66, 46, dark);
        list_rect(a, 30, y + 44, 66, 39, light);
        char nm[300];
        fit_text(a, a->mv_names[i], nm, sizeof nm, 32, a->LW - 160);
        if (y + 68 > top + 20)
            draw_text(a, 120, y + 68, 32, 0x1A1A1A, nm);
        list_rect(a, 30, y + MV_ROW - 1, a->LW - 60, 1, a->c_light);
    }
    if (a->mv_n == 0)
        draw_centered(a, top + 120, 28, 0x909090, tr(S_NO_SUBFOLDERS));

    // Header: [‹] title
    ui_rect(a, 0, 0, a->LW, HDR_H, a->c_panel);
    ui_rect(a, 0, HDR_H - 3, a->LW, 3, a->c_blue);
    int tx = 30;
    char title[300];
    char where[400];
    if (a->mv_rel[0]) {
        draw_chevron(a, 30, 38, 44, a->c_white);
        tx = 90;
        const char *b = strrchr(a->mv_rel, '/');
        snprintf(where, sizeof where, tr(S_MOVE_TO), b ? b + 1 : a->mv_rel);
    } else {
        snprintf(where, sizeof where, tr(S_MOVE_TO), tr(S_LIBRARY));
    }
    fit_text(a, where, title, sizeof title, 40, a->LW - tx - 30);
    draw_text(a, tx, 76, 40, 0xFFFFFF, title);

    // Bottom: [Cancel] [Move here]
    ui_rect(a, 0, bottom, a->LW, a->LH - bottom, a->c_panel);
    int w = (a->LW - 80) / 2;
    draw_button(a, 30, bottom + 25, w, 70, tr(S_CANCEL), 28);
    int same = !move_useful(a);
    ui_rect(a, 50 + w, bottom + 25, w, 70, same ? a->c_button : a->c_blue);
    float tw = text_width(a, tr(S_MOVE_HERE), 28);
    draw_text(a, 50 + w + (w - tw) / 2, bottom + 70, 28, same ? 0x909090 : 0xFFFFFF, tr(S_MOVE_HERE));
}

static void move_tap(struct app *a, int x, int y)
{
    int bottom = mv_bar_y(a), w = (a->LW - 80) / 2;
    if (y >= bottom) {
        if (x < 30 + w + 10) {
            sheet_close(a, 0);
        } else {
            do_move_selected(a);
            sheet_close(a, 1);
        }
        return;
    }
    if (y < HDR_H) {
        if (x < 200 && a->mv_rel[0]) {
            char *s = strrchr(a->mv_rel, '/');
            if (s) *s = 0; else a->mv_rel[0] = 0;
            mv_load(a);
        }
        compose(a);
        return;
    }
    int i = (y - HDR_H + a->mv_scroll) / MV_ROW;
    if (i >= 0 && i < a->mv_n) {
        char nr[512];
        if (a->mv_rel[0])
            snprintf(nr, sizeof nr, "%.250s/%.250s", a->mv_rel, a->mv_names[i]);
        else
            snprintf(nr, sizeof nr, "%s", a->mv_names[i]);
        snprintf(a->mv_rel, sizeof a->mv_rel, "%s", nr);
        mv_load(a);
    }
    compose(a);
}

/* ---------- On-screen keyboard ---------- */

enum { K_CHAR, K_SHIFT, K_BS, K_SPACE, K_OK, K_CANCEL, K_LEFT, K_RIGHT, K_SYM, K_ENTER };
struct key { int x, y, w, h, code; char label[8]; };

static const char *kb_rows[LANG_COUNT][3][11] = {
    { { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "ß" },
      { "q", "w", "e", "r", "t", "z", "u", "i", "o", "p", "ü" },
      { "a", "s", "d", "f", "g", "h", "j", "k", "l", "ö", "ä" } },
    { { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "'" },
      { "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "(" },
      { "a", "s", "d", "f", "g", "h", "j", "k", "l", ")", "&" } },
};
static const char *kb_row3[LANG_COUNT][7] = {
    { "y", "x", "c", "v", "b", "n", "m" },
    { "z", "x", "c", "v", "b", "n", "m" },
};

// Second page: symbols. Characters not allowed in file names (\ / : * ? " < > |) are left out on purpose.
static const char *kb_sym_rows[3][11] = {
    { "!", "@", "#", "$", "%", "&", "(", ")", "[", "]", "_" },
    { "+", "=", "~", "^", "'", "`", ",", ";", "{", "}", "€" },
    { "§", "°", "«", "»", "£", "©", "®", "²", "³", "½", "·" },
};
static const char *kb_sym_row3[7] = { "é", "è", "ê", "á", "à", "ç", "ñ" };

static void key_upper(const char *in, char *out, size_t len)
{
    const unsigned char *u = (const unsigned char *)in;
    // Latin-1 letters in UTF-8 (C3 A0..BE except ÷): upper case = 0x20 less. ß stays.
    if (u[0] == 0xC3 && u[1] >= 0xA0 && u[1] <= 0xBE && u[1] != 0xB7 && !u[2])
        snprintf(out, len, "%c%c", 0xC3, u[1] - 0x20);
    else if (u[0] >= 'a' && u[0] <= 'z' && !u[1]) snprintf(out, len, "%c", u[0] - 32);
    else snprintf(out, len, "%s", in);
}

static int kb_top(struct app *a, int *kh)
{
    *kh = a->rot ? 76 : 92;
    return a->LH - (5 * *kh + 4 * 8 + 14);
}

// Compute all key positions (shared by drawing and hit testing)
static int kb_keys(struct app *a, struct key *k)
{
    int kh, top = kb_top(a, &kh), m = 12, gap = 8;
    float u = (a->LW - 2 * m - 10 * gap) / 11.0f;
    int n = 0;
    #define KEY(col, units, row, c, lbl) do { \
        k[n].x = m + (int)((col) * (u + gap)); k[n].y = top + (row) * (kh + gap); \
        k[n].w = (int)((units) * u + ((units) - 1) * gap); k[n].h = kh; k[n].code = (c); \
        snprintf(k[n].label, sizeof k[n].label, "%s", lbl); n++; } while (0)
    if (a->kb_sym) {
        for (int r = 0; r < 3; r++)
            for (int i = 0; i < 11; i++)
                KEY(i, 1, r, K_CHAR, kb_sym_rows[r][i]);
        KEY(0, 2, 3, K_SHIFT, "");
        for (int i = 0; i < 7; i++) {
            char up[8];
            if (a->kb_shift)
                key_upper(kb_sym_row3[i], up, sizeof up);
            else
                snprintf(up, sizeof up, "%s", kb_sym_row3[i]);
            KEY(2 + i, 1, 3, K_CHAR, up);
        }
        goto row3_rest;
    }
    for (int r = 0; r < 3; r++)
        for (int i = 0; i < 11; i++) {
            char up[8];
            if (a->kb_shift)
                key_upper(kb_rows[cur_lang][r][i], up, sizeof up);
            else
                snprintf(up, sizeof up, "%s", kb_rows[cur_lang][r][i]);
            KEY(i, 1, r, K_CHAR, up);
        }
    KEY(0, 2, 3, K_SHIFT, "");
    for (int i = 0; i < 7; i++) {
        char up[8];
        if (a->kb_shift)
            key_upper(kb_row3[cur_lang][i], up, sizeof up);
        else
            snprintf(up, sizeof up, "%s", kb_row3[cur_lang][i]);
        KEY(2 + i, 1, 3, K_CHAR, up);
    }
row3_rest:
    KEY(9, 2, 3, K_BS, "");
    KEY(0, 1, 4, K_CANCEL, "");
    KEY(1, 1, 4, K_SYM, a->kb_sym ? "ABC" : "#+=");
    KEY(2, 1, 4, K_CHAR, "-");
    if (a->kb_purpose == KB_EDIT) {
        KEY(3, 2, 4, K_SPACE, "");
        KEY(5, 1, 4, K_ENTER, "");
    } else {
        KEY(3, 3, 4, K_SPACE, "");
    }
    KEY(6, 1, 4, K_CHAR, ".");
    KEY(7, 1, 4, K_LEFT, "");
    KEY(8, 1, 4, K_RIGHT, "");
    KEY(9, 2, 4, K_OK, "");
    #undef KEY
    return n;
}

static void draw_keys(struct app *a);
static void draw_search(struct app *a);

static float sub_width(struct app *a, const char *s, int from, int to, float size)
{
    char tmp[300];
    int n = to - from;
    if (n <= 0)
        return 0;
    if (n > (int)sizeof tmp - 1) n = sizeof tmp - 1;
    memcpy(tmp, s + from, n);
    tmp[n] = 0;
    return text_width(a, tmp, size);
}

// Visible part of the input text, so that the cursor is always inside
static int kb_vis_start;

static void kb_visible(struct app *a, float size, float maxw, char *out, size_t outlen, int *cur_x)
{
    const char *b = a->kb_buf;
    int cur = a->kb_cur, len = strlen(b), start = 0, end;
    while (start < cur && sub_width(a, b, start, cur, size) > maxw) {
        start++;
        while (start < cur && (b[start] & 0xC0) == 0x80) start++;
    }
    end = cur;
    while (end < len) {
        int next = end + 1;
        while (next < len && (b[next] & 0xC0) == 0x80) next++;
        if (sub_width(a, b, start, next, size) > maxw)
            break;
        end = next;
    }
    int n = end - start;
    if (n > (int)outlen - 1) n = outlen - 1;
    memcpy(out, b + start, n);
    out[n] = 0;
    *cur_x = (int)sub_width(a, b, start, cur, size);
    kb_vis_start = start;
}

// Tap/drag in the input field: move the cursor under the finger
static void kb_cursor_from_x(struct app *a, float size, float maxw, int text_x, int x)
{
    char vis[300];
    int curx;
    kb_visible(a, size, maxw, vis, sizeof vis, &curx);
    const char *b = a->kb_buf;
    int len = strlen(b), pos = kb_vis_start;
    float w = 0, target = x - text_x;
    if (target < 0 && pos > 0) {
        pos--;
        while (pos > 0 && (b[pos] & 0xC0) == 0x80) pos--;
        a->kb_cur = pos;
        return;
    }
    while (pos < len) {
        int c, n = fz_chartorune(&c, b + pos);
        int gid = fz_encode_character(a->ctx, a->font, c);
        float cw = fz_advance_glyph(a->ctx, a->font, gid, 0) * size;
        if (w + cw / 2 > target)
            break;
        w += cw;
        pos += n;
    }
    a->kb_cur = pos;
}

// Is (x, y) in the keyboard's input field? Returns font size, width and text x.
static int kb_field_hit(struct app *a, int x, int y, float *size, float *maxw, int *text_x)
{
    if (a->kb_purpose == KB_SEARCH) {
        *size = 32; *maxw = a->LW - 160; *text_x = 90;
        return y >= 15 && y < 105 && x >= 20 && x < a->LW - 20;
    }
    if (a->kb_purpose == KB_EDIT)
        return 0;
    *size = 36; *maxw = a->LW - 120; *text_x = 50;
    return y >= 95 && y < 205 && x >= 20 && x < a->LW - 20;
}

static void draw_keyboard(struct app *a)
{
    if (a->kb_purpose == KB_SEARCH) {
        draw_search(a);
        return;
    }
    ui_rect(a, 0, 0, a->LW, a->LH, a->c_panel);
    // Title and input field
    draw_text(a, 30, 70, 34, 0xDDDDDD, tr(a->kb_purpose == KB_NEWDIR ? S_NEW_FOLDER :
                                          a->kb_purpose == KB_NEWNOTE ? S_NEW_NOTE : S_RENAME));
    int fy = 105, fh = 90;
    ui_rect(a, 30, fy, a->LW - 60, fh, a->c_white);
    ui_rect(a, 30, fy + fh - 4, a->LW - 60, 4, a->c_blue);
    char vis[300];
    int curx;
    kb_visible(a, 36, a->LW - 120, vis, sizeof vis, &curx);
    draw_text(a, 50, fy + 60, 36, 0x1A1A1A, vis);
    ui_rect(a, 50 + curx + 1, fy + 20, 3, 50, a->c_blue);
    draw_keys(a);
}

static void draw_keys(struct app *a)
{
    struct key k[64];
    int n = kb_keys(a, k);
    for (int i = 0; i < n; i++) {
        uint32_t bg = k[i].code == K_OK ? a->c_blue : i == a->kb_hl ? a->c_grey : a->c_button;
        if (k[i].code == K_SHIFT && a->kb_shift)
            bg = a->c_white;
        ui_rect(a, k[i].x, k[i].y, k[i].w, k[i].h, bg);
        int cxk = k[i].x + k[i].w / 2, cyk = k[i].y + k[i].h / 2;
        uint32_t fg = k[i].code == K_SHIFT && a->kb_shift ? a->c_panel : a->c_white;
        switch (k[i].code) {
        case K_CHAR: {
            float tw = text_width(a, k[i].label, 34);
            draw_text(a, cxk - tw / 2, cyk + 12, 34, 0xFFFFFF, k[i].label);
            break;
        }
        case K_SHIFT:
            for (int j = 0; j < 14; j++)
                ui_rect(a, cxk - j, cyk - 16 + j, 2 * j + 1, 1, fg);
            ui_rect(a, cxk - 6, cyk - 2, 13, 16, fg);
            break;
        case K_BS:
            for (int j = 0; j < 14; j++)
                ui_rect(a, cxk - 26 + j, cyk - j, 1, 2 * j + 1, fg);
            ui_rect(a, cxk - 12, cyk - 13, 36, 27, fg);
            icon_line(a, cxk - 1, cyk - 7, cxk + 13, cyk + 7, 3, bg);
            icon_line(a, cxk - 1, cyk + 7, cxk + 13, cyk - 7, 3, bg);
            break;
        case K_ENTER:
            ui_rect(a, cxk + 8, cyk - 14, 4, 18, fg);
            ui_rect(a, cxk - 10, cyk + 1, 22, 4, fg);
            for (int j = 0; j < 9; j++)
                ui_rect(a, cxk - 18 + j, cyk + 3 - j, 1, 2 * j + 1, fg);
            break;
        case K_SYM: {
            float tw = text_width(a, k[i].label, 24);
            draw_text(a, cxk - tw / 2, cyk + 9, 24, 0xFFFFFF, k[i].label);
            break;
        }
        case K_LEFT:
        case K_RIGHT:
            for (int j = 0; j < 14; j++) {
                int col = k[i].code == K_LEFT ? cxk - 7 + j : cxk + 7 - j;
                ui_rect(a, col, cyk - j, 1, 2 * j + 1, fg);
            }
            break;
        case K_SPACE:
            ui_rect(a, cxk - 40, cyk + 8, 80, 4, fg);
            ui_rect(a, cxk - 40, cyk, 4, 12, fg);
            ui_rect(a, cxk + 36, cyk, 4, 12, fg);
            break;
        case K_OK:
            icon_line(a, cxk - 18, cyk, cxk - 5, cyk + 13, 5, fg);
            icon_line(a, cxk - 5, cyk + 13, cxk + 20, cyk - 13, 5, fg);
            break;
        case K_CANCEL:
            icon_line(a, cxk - 14, cyk - 14, cxk + 14, cyk + 14, 5, fg);
            icon_line(a, cxk - 14, cyk + 14, cxk + 14, cyk - 14, 5, fg);
            break;
        }
    }
}

static void do_new_note(struct app *a, const char *name);

static void kb_commit(struct app *a)
{
    char name[256];
    const char *s = a->kb_buf;
    while (*s == ' ') s++;
    snprintf(name, sizeof name, "%s", s);
    size_t n = strlen(name);
    while (n && name[n - 1] == ' ') name[--n] = 0;
    if (!n || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        sheet_close(a, 0);
        return;
    }
    if (a->kb_purpose == KB_NEWNOTE) {
        do_new_note(a, name);
        return;
    }
    if (a->kb_purpose == KB_NEWDIR)
        do_new_folder(a, name);
    else
        do_rename(a, name);
    sheet_close(a, 1);
}

static void search_filter(struct app *a);

static void ed_key(struct app *a, const struct key *k);

static void kb_press(struct app *a, int x, int y)
{
    struct key k[64];
    int n = kb_keys(a, k);
    for (int i = 0; i < n; i++) {
        if (x < k[i].x - 4 || x >= k[i].x + k[i].w + 4 || y < k[i].y - 4 || y >= k[i].y + k[i].h + 4)
            continue;
        int c = k[i].code;
        if (c == K_CHAR || c == K_SPACE || c == K_BS || c == K_LEFT || c == K_RIGHT || c == K_ENTER) {
            if (!a->rep_at)
                a->rep_at = now_ms() + KREP_DELAY;
            a->rep_kind = 1;
            a->rep_x = x;
            a->rep_y = y;
        } else {
            a->rep_at = 0;
        }
        if (a->kb_purpose == KB_EDIT) {
            a->kb_hl = i;
            ed_key(a, &k[i]);
            if (a->sheet == SH_EDIT)
                compose(a);
            return;
        }
        size_t len = strlen(a->kb_buf);
        switch (k[i].code) {
        case K_CHAR:
        case K_SPACE: {
            const char *c = k[i].code == K_SPACE ? " " : k[i].label;
            size_t cl = strlen(c);
            if (len + cl < 100) {
                memmove(a->kb_buf + a->kb_cur + cl, a->kb_buf + a->kb_cur, len - a->kb_cur + 1);
                memcpy(a->kb_buf + a->kb_cur, c, cl);
                a->kb_cur += cl;
            }
            if (k[i].code == K_CHAR)
                a->kb_shift = 0;
            break;
        }
        case K_LEFT:
            if (a->kb_cur > 0) {
                a->kb_cur--;
                while (a->kb_cur > 0 && (a->kb_buf[a->kb_cur] & 0xC0) == 0x80) a->kb_cur--;
            }
            break;
        case K_RIGHT:
            if (a->kb_cur < (int)len) {
                a->kb_cur++;
                while (a->kb_cur < (int)len && (a->kb_buf[a->kb_cur] & 0xC0) == 0x80) a->kb_cur++;
            }
            break;
        case K_SHIFT:
            a->kb_shift = !a->kb_shift;
            break;
        case K_SYM:
            a->kb_sym = !a->kb_sym;
            break;
        case K_BS: {
            int c = a->kb_cur;
            if (c == 0)
                break;
            int st = c - 1;
            while (st > 0 && (a->kb_buf[st] & 0xC0) == 0x80) st--;
            memmove(a->kb_buf + st, a->kb_buf + c, len - c + 1);
            a->kb_cur = st;
            break;
        }
        case K_OK:
            if (a->kb_purpose == KB_SEARCH) {
                a->kb_hidden = 1;
                compose(a);
                return;
            }
            kb_commit(a);
            return;
        case K_CANCEL:
            sheet_close(a, 0);
            return;
        }
        if (a->kb_purpose == KB_SEARCH)
            search_filter(a);
        a->kb_hl = i;
        compose(a);
        return;
    }
}

static void open_keyboard(struct app *a, int purpose, const char *text)
{
    a->sheet = SH_KEYBOARD;
    a->kb_purpose = purpose;
    a->kb_hl = -1;
    snprintf(a->kb_buf, sizeof a->kb_buf, "%s", text);
    a->kb_cur = strlen(a->kb_buf);
    a->kb_sym = 0;
    a->kb_shift = text[0] == 0;
}

/* ---------- Action sheet and delete confirmation ---------- */

static void card_geom(struct app *a, int h, int *x, int *y, int *w)
{
    *w = a->LW - 60 < 640 ? a->LW - 60 : 640;
    *x = (a->LW - *w) / 2;
    *y = (a->LH - h) / 2;
}

static void sel_display_name(struct app *a, char *out, size_t len, float size, float maxw)
{
    char tmp[300];
    snprintf(tmp, sizeof tmp, "%s", a->sel.name);
    size_t n = strlen(tmp);
    (void)n;
    if (a->sel.kind != E_DIR)
        strip_doc_ext(tmp);
    fit_text(a, tmp, out, len, size, maxw);
}

static void draw_confirm(struct app *a)
{
    int x, y, w, h = 300;
    card_geom(a, h, &x, &y, &w);
    ui_rect(a, x, y, w, h, a->c_panel);
    char nm[300], q[400];
    int cnt = sel_count(a);
    sel_display_name(a, nm, sizeof nm, 30, w - 200);
    if (cnt > 1)
        snprintf(q, sizeof q, tr(S_DEL_MULTI_Q), cnt);
    else
        snprintf(q, sizeof q, tr(a->sel.kind == E_DIR ? S_DEL_DIR_Q : S_DEL_BOOK_Q), nm);
    char line[400];
    fit_text(a, q, line, sizeof line, 30, w - 60);
    draw_text(a, x + 30, y + 70, 30, 0xFFFFFF, line);
    if (cnt == 1 && a->sel.kind == E_DIR) {
        char sub[100];
        if (a->sel.nbooks == 1)
            snprintf(sub, sizeof sub, "%s", tr(S_BOOK_1));
        else
            snprintf(sub, sizeof sub, tr(S_BOOKS_N), a->sel.nbooks);
        draw_text(a, x + 30, y + 115, 26, 0xB0B0B0, sub);
    }
    draw_text(a, x + 30, y + 160, 24, 0xB0B0B0, tr(S_CANT_UNDO));
    int bw = (w - 80) / 2;
    draw_button(a, x + 30, y + h - 100, bw, 70, tr(S_CANCEL), 28);
    ui_rect(a, x + 50 + bw, y + h - 100, bw, 70, fb_color(a->fb, 0xC0, 0x39, 0x2B));
    float tw = text_width(a, tr(S_DELETE), 28);
    draw_text(a, x + 50 + bw + (bw - tw) / 2, y + h - 55, 28, 0xFFFFFF, tr(S_DELETE));
}

static void confirm_tap(struct app *a, int x, int y)
{
    int cx, cy, w, h = 300;
    card_geom(a, h, &cx, &cy, &w);
    int bw = (w - 80) / 2;
    if (y >= cy + h - 100 && y < cy + h - 30) {
        if (x >= cx + 50 + bw && x < cx + 50 + 2 * bw) {
            do_delete_selected(a);
            sheet_close(a, 1);
            return;
        }
        if (x >= cx + 30 && x < cx + 30 + bw) {
            sheet_close(a, 0);
            return;
        }
    }
    if (x < cx || x >= cx + w || y < cy || y >= cy + h)
        sheet_close(a, 0);
}

/* ---------- Search ---------- */
//
// Opening the search collects all folders and books once (internal + SD, all levels);
// each key press then only filters this list in memory.

#define SEARCH_MAX  3000
#define SR_ROW      110

struct sitem {
    char name[256];
    char path[512];
    char rel[512];
    char key[300];
    int dir, sd;
};

static struct sitem *s_items;
static int s_n;
static int *s_res, s_nres;

static void search_add_dir(const char *base, const char *rel, int sd, int depth)
{
    char dir[1024];
    join(dir, sizeof dir, base, rel, NULL);
    DIR *d = opendir(dir);
    if (!d)
        return;
    struct dirent *de;
    while ((de = readdir(d)) && s_n < SEARCH_MAX) {
        if (is_hidden_name(de->d_name) || (sd && !rel[0] && sd_hidden(de->d_name)))
            continue;
        char p[1300];
        struct stat st;
        snprintf(p, sizeof p, "%s/%s", dir, de->d_name);
        if (stat(p, &st) != 0 || strlen(p) >= sizeof s_items->path)
            continue;
        int isdir = S_ISDIR(st.st_mode);
        if (!isdir && !is_doc_name(de->d_name))
            continue;
        char r[600];
        if (rel[0])
            snprintf(r, sizeof r, "%.250s/%.250s", rel, de->d_name);
        else
            snprintf(r, sizeof r, "%.255s", de->d_name);
        int dup = 0;
        if (isdir)
            for (int i = 0; i < s_n; i++)
                if (s_items[i].dir && strcmp(s_items[i].rel, r) == 0)
                    dup = 1;
        if (!dup) {
            struct sitem *it = &s_items[s_n++];
            memset(it, 0, sizeof *it);
            snprintf(it->name, sizeof it->name, "%s", de->d_name);
            snprintf(it->path, sizeof it->path, "%s", p);
            snprintf(it->rel, sizeof it->rel, "%.511s", isdir ? r : rel);
            char nm[256];
            snprintf(nm, sizeof nm, "%s", de->d_name);
            size_t n = strlen(nm);
            (void)n;
            if (!isdir)
                strip_doc_ext(nm);
            sort_key(nm, it->key, sizeof it->key);
            it->dir = isdir;
            it->sd = sd && !isdir;
        }
        if (isdir && depth < 8)
            search_add_dir(base, r, sd, depth + 1);
    }
    closedir(d);
}

static int sitem_cmp(const void *pa, const void *pb)
{
    const struct sitem *x = pa, *y = pb;
    if (x->dir != y->dir)
        return y->dir - x->dir;
    return name_order(x->name, y->name);
}

static void search_filter(struct app *a)
{
    char q[300];
    const char *t = a->kb_buf;
    while (*t == ' ') t++;
    sort_key(t, q, sizeof q);
    size_t n = strlen(q);
    while (n && q[n - 1] == ' ') q[--n] = 0;
    s_nres = 0;
    a->sr_scroll = 0;
    if (!q[0])
        return;
    for (int i = 0; i < s_n; i++)
        if (strstr(s_items[i].key, q))
            s_res[s_nres++] = i;
}

static void open_search(struct app *a)
{
    if (!s_items) {
        s_items = malloc(SEARCH_MAX * sizeof *s_items);
        s_res = malloc(SEARCH_MAX * sizeof *s_res);
        if (!s_items || !s_res)
            return;
    }
    s_n = 0;
    search_add_dir(lib_root, "", 0, 0);
    if (sd_mounted())
        search_add_dir(sd_root, "", 1, 0);
    qsort(s_items, s_n, sizeof *s_items, sitem_cmp);
    open_keyboard(a, KB_SEARCH, "");
    a->kb_shift = 0;
    a->kb_hidden = 0;
    a->sr_hl = -1;
    search_filter(a);
}

// Magnifier icon
static void icon_search(struct app *a, int cx, int cy, int r, uint32_t c, uint32_t bg)
{
    int mx = cx - 4, my = cy - 4;
    icon_line(a, mx + r / 2, my + r / 2, mx + r + 6, my + r + 6, 6, c);
    ui_disc(a, mx, my, r, c);
    ui_disc(a, mx, my, r - 4, bg);
}

static int sr_bottom(struct app *a)
{
    int kh;
    return a->kb_hidden ? a->LH : kb_top(a, &kh) - 8;
}

static void draw_keys(struct app *a);

static void draw_search(struct app *a)
{
    ui_rect(a, 0, 0, a->LW, a->LH, a->c_white);
    int top = HDR_H, bottom = sr_bottom(a);

    if (!s_nres) {
        const char *msg = a->kb_buf[0] ? tr(S_SEARCH_NONE) : tr(S_SEARCH_HINT);
        draw_centered(a, top + 90, 28, 0x909090, msg);
    }
    for (int k = 0; k < s_nres; k++) {
        int y = top + k * SR_ROW - a->sr_scroll;
        if (y + SR_ROW <= top || y >= bottom)
            continue;
        struct sitem *it = &s_items[s_res[k]];
        if (k == a->sr_hl)
            ui_rect(a, 0, y < top ? top : y, a->LW, SR_ROW - (y < top ? top - y : 0), a->c_light);
        // Icon: folder or page
        if (it->dir) {
            uint32_t dark = fb_color(a->fb, 0xE0, 0xA8, 0x30), light = fb_color(a->fb, 0xF5, 0xC8, 0x50);
            list_rect(a, 30, y + 30, 26, 9, dark);
            list_rect(a, 30, y + 36, 60, 42, dark);
            list_rect(a, 30, y + 43, 60, 35, light);
        } else if (y + 22 >= top) {
            draw_page_icon(a, 60, y + 55, a->c_grey, a->c_white);
        }
        int maxw = a->LW - 140 - (it->sd ? 50 : 0);
        char nm[300], buf[300];
        snprintf(buf, sizeof buf, "%s", it->name);
        size_t n = strlen(buf);
        (void)n;
        if (!it->dir)
            strip_doc_ext(buf);
        fit_text(a, buf, nm, sizeof nm, 30, maxw);
        if (y + 50 > top + 10)
            draw_text(a, 120, y + 50, 30, 0x1A1A1A, nm);
        // Location: which folder?
        char where[600], loc[300];
        if (it->dir) {
            snprintf(where, sizeof where, "%s", it->rel);
            char *s = strrchr(where, '/');
            if (s) *s = 0; else snprintf(where, sizeof where, "%s", tr(S_LIBRARY));
        } else {
            snprintf(where, sizeof where, "%s", it->rel[0] ? it->rel : tr(S_LIBRARY));
        }
        fit_text(a, where, loc, sizeof loc, 22, maxw);
        if (y + 88 > top + 10)
            draw_text(a, 120, y + 88, 22, 0x808080, loc);
        if (it->sd)
            draw_sd_icon(a, a->LW - 30 - 26, y + 36, 26, 34);
        list_rect(a, 30, y + SR_ROW - 1, a->LW - 60, 1, a->c_light);
    }

    // Top: search field
    ui_rect(a, 0, 0, a->LW, HDR_H, a->c_panel);
    ui_rect(a, 0, HDR_H - 3, a->LW, 3, a->c_blue);
    ui_rect(a, 20, 22, a->LW - 40, 76, a->c_white);
    icon_search(a, 55, 60, 13, a->c_grey, a->c_white);
    char vis[300];
    int curx;
    kb_visible(a, 32, a->LW - 160, vis, sizeof vis, &curx);
    draw_text(a, 90, 72, 32, 0x1A1A1A, vis);
    if (!a->kb_hidden)
        ui_rect(a, 90 + curx + 1, 38, 3, 44, a->c_blue);
    if (!a->kb_hidden) {
        int kh, kt = kb_top(a, &kh);
        ui_rect(a, 0, kt - 8, a->LW, a->LH - kt + 8, a->c_panel);
        draw_keys(a);
    }
}

static void search_tap(struct app *a, int x, int y)
{
    (void)x;
    if (y < HDR_H) {
        a->kb_hidden = 0;
        compose(a);
        return;
    }
    if (y >= sr_bottom(a))
        return;
    int k = (y - HDR_H + a->sr_scroll) / SR_ROW;
    if (k < 0 || k >= s_nres)
        return;
    struct sitem *it = &s_items[s_res[k]];
    a->sheet = SH_NONE;
    if (it->dir) {
        snprintf(a->lib_dir, sizeof a->lib_dir, "%s", it->rel);
        a->lib_scroll = 0;
        lib_load(a);
        compose(a);
    } else {
        char path[512];
        snprintf(path, sizeof path, "%s", it->path);
        if (!open_entry(a, path))
            snprintf(a->toast, sizeof a->toast, "%s", tr(S_OPEN_ERR));
        compose(a);
    }
}

/* ---------- "+" menu: folder, note or voice memo ---------- */

static void newchoice_geom(struct app *a, int *x, int *y, int *w, int *h, int *bw)
{
    *h = 300;
    card_geom(a, *h, x, y, w);
    *bw = (*w - 100) / 3;
}

static void draw_newchoice(struct app *a)
{
    int x, y, w, h, bw;
    newchoice_geom(a, &x, &y, &w, &h, &bw);
    ui_rect(a, x, y, w, h, a->c_panel);
    draw_text(a, x + 30, y + 64, 34, 0xFFFFFF, tr(S_CREATE));
    for (int i = 0; i < 3; i++) {
        int bx = x + 30 + i * (bw + 20), by = y + 100;
        ui_rect(a, bx, by, bw, 170, a->c_button);
        int cx = bx + bw / 2;
        if (i == 0) {
            uint32_t dark = fb_color(a->fb, 0xE0, 0xA8, 0x30), light = fb_color(a->fb, 0xF5, 0xC8, 0x50);
            ui_rect(a, cx - 40, by + 28, 30, 10, dark);
            ui_rect(a, cx - 40, by + 34, 80, 56, dark);
            ui_rect(a, cx - 40, by + 42, 80, 48, light);
        } else if (i == 1) {
            draw_page_icon_w(a, cx, by + 62, 48, a->c_white);
        } else {
            draw_mic(a, cx, by + 64, 78, a->c_white, a->c_button);
        }
        const char *t = tr(i == 0 ? S_FOLDER : i == 1 ? S_NOTE : S_MEMO);
        char tt[64];
        int fs = text_width(a, t, 30) <= bw - 16 ? 30 : 26;
        fit_text(a, t, tt, sizeof tt, fs, bw - 12);
        float tw = text_width(a, tt, fs);
        draw_text(a, cx - tw / 2, by + 145, fs, 0xFFFFFF, tt);
    }
}

static void start_memo(struct app *a);
static void draw_mic(struct app *a, int cx, int cy, int s, uint32_t c, uint32_t bg);

static void newchoice_tap(struct app *a, int x0, int y0)
{
    int x, y, w, h, bw;
    newchoice_geom(a, &x, &y, &w, &h, &bw);
    if (y0 >= y + 100 && y0 < y + 270) {
        if (x0 >= x + 30 && x0 < x + 30 + bw) {
            open_keyboard(a, KB_NEWDIR, "");
            compose(a);
            return;
        }
        if (x0 >= x + 50 + bw && x0 < x + 50 + 2 * bw) {
            open_keyboard(a, KB_NEWNOTE, "");
            compose(a);
            return;
        }
        if (x0 >= x + 70 + 2 * bw && x0 < x + 70 + 3 * bw) {
            start_memo(a);
            return;
        }
    }
    sheet_close(a, 0);
}

static void draw_sheet(struct app *a)
{
    switch (a->sheet) {
    case SH_CONFIRM:
        ui_blend(a, 0, 0, a->LW, a->LH, a->c_black, 150);
        draw_confirm(a);
        break;
    case SH_KEYBOARD:
        draw_keyboard(a);
        break;
    case SH_MOVE:
        draw_move(a);
        break;
    case SH_USB:
        draw_usb_screen(a);
        break;
    case SH_NEWCHOICE:
        ui_blend(a, 0, 0, a->LW, a->LH, a->c_black, 150);
        draw_newchoice(a);
        break;
    default:
        break;
    }
}

// Touch while a sheet is open
static void sheet_down(struct app *a, int x, int y)
{
    a->down_x = x;
    a->down_y = y;
    a->scrolling = 0;
    a->tap_pending = 1;
    float fs, fw;
    int ftx;
    if (a->sheet == SH_KEYBOARD && kb_field_hit(a, x, y, &fs, &fw, &ftx)) {
        a->kb_field_drag = 1;
        a->tap_pending = 0;
        a->kb_hidden = 0;
        kb_cursor_from_x(a, fs, fw, ftx, x);
        compose(a);
        return;
    }
    if (a->sheet == SH_KEYBOARD && a->kb_purpose == KB_SEARCH && (a->kb_hidden || y < sr_bottom(a))) {
        a->down_scroll = a->sr_scroll;
        int k = y >= HDR_H ? (y - HDR_H + a->sr_scroll) / SR_ROW : -1;
        a->sr_hl = k >= 0 && k < s_nres ? k : -1;
        if (a->sr_hl >= 0)
            compose(a);
    } else if (a->sheet == SH_KEYBOARD) {
        a->tap_pending = 0;
        kb_press(a, x, y);
    } else if (a->sheet == SH_MOVE) {
        a->down_scroll = a->mv_scroll;
        int i = y >= HDR_H && y < mv_bar_y(a) ? (y - HDR_H + a->mv_scroll) / MV_ROW : -1;
        a->mv_hl = i < a->mv_n ? i : -1;
        if (a->mv_hl >= 0)
            compose(a);
    }
}

static int sheet_move(struct app *a, int x, int y)
{
    if (a->kb_field_drag) {
        float fs, fw;
        int ftx, old = a->kb_cur;
        kb_field_hit(a, x, a->kb_purpose == KB_SEARCH ? 50 : 150, &fs, &fw, &ftx);
        kb_cursor_from_x(a, fs, fw, ftx, x);
        return a->kb_cur != old;
    }
    if (a->sheet == SH_KEYBOARD && a->kb_purpose == KB_SEARCH && a->tap_pending) {
        int dy = y - a->down_y;
        if (!a->scrolling && abs(dy) > SCROLL_SLOP) {
            a->scrolling = 1;
            a->sr_hl = -1;
        }
        if (!a->scrolling)
            return 0;
        int max = s_nres * SR_ROW - (sr_bottom(a) - HDR_H);
        int sc = a->down_scroll - dy;
        if (sc > max) sc = max;
        if (sc < 0) sc = 0;
        if (sc == a->sr_scroll)
            return 0;
        a->sr_scroll = sc;
        return 1;
    }
    if (a->sheet != SH_MOVE || !a->tap_pending)
        return 0;
    int dy = y - a->down_y;
    if (!a->scrolling && abs(dy) > SCROLL_SLOP) {
        a->scrolling = 1;
        a->mv_hl = -1;
    }
    if (!a->scrolling)
        return 0;
    int max = a->mv_n * MV_ROW - (mv_bar_y(a) - HDR_H);
    int s = a->down_scroll - dy;
    if (s > max) s = max;
    if (s < 0) s = 0;
    if (s == a->mv_scroll)
        return 0;
    a->mv_scroll = s;
    return 1;
}

static void sheet_up(struct app *a)
{
    if (a->kb_field_drag) {
        a->kb_field_drag = 0;
        return;
    }
    if (a->sheet == SH_KEYBOARD && a->kb_purpose == KB_SEARCH && a->tap_pending) {
        a->tap_pending = 0;
        a->sr_hl = -1;
        if (a->scrolling) {
            a->scrolling = 0;
            compose(a);
        } else {
            search_tap(a, a->down_x, a->down_y);
        }
        return;
    }
    if (a->sheet == SH_KEYBOARD) {
        if (a->kb_hl >= 0) {
            a->kb_hl = -1;
            compose(a);
        }
        return;
    }
    if (!a->tap_pending)
        return;
    a->tap_pending = 0;
    a->mv_hl = -1;
    if (a->scrolling) {
        a->scrolling = 0;
        compose(a);
        return;
    }
    switch (a->sheet) {
    case SH_CONFIRM: confirm_tap(a, a->down_x, a->down_y); break;
    case SH_MOVE:    move_tap(a, a->down_x, a->down_y); break;
    case SH_USB:     usb_tap(a, a->down_x, a->down_y); break;
    case SH_NEWCHOICE: newchoice_tap(a, a->down_x, a->down_y); break;
    default: break;
    }
}

/* ---------- Multi-select ---------- */
//
// A long press starts selection mode; each tap then toggles an entry.
// Top: [✕] "3 selected" ... [all] [✎] [→📁] [🗑]

static int sel_count(struct app *a)
{
    int n = 0;
    for (int i = 0; i < a->nent; i++)
        n += a->ent[i].selected;
    return n;
}

static struct entry *sel_first(struct app *a)
{
    for (int i = 0; i < a->nent; i++)
        if (a->ent[i].selected)
            return &a->ent[i];
    return NULL;
}

static void sel_header_geom(struct app *a, int *xs)
{
    int x = a->LW - 30 - 80;
    for (int i = 3; i >= 0; i--, x -= 96)
        xs[i] = x;
}

static void icon_x(struct app *a, int cx, int cy, int r, int w, uint32_t c)
{
    icon_line(a, cx - r, cy - r, cx + r, cy + r, w, c);
    icon_line(a, cx - r, cy + r, cx + r, cy - r, w, c);
}

// Trash can
static void icon_trash(struct app *a, int cx, int cy, uint32_t c, uint32_t bg)
{
    ui_rect(a, cx - 6, cy - 18, 12, 4, c);
    ui_rect(a, cx - 16, cy - 14, 32, 4, c);
    ui_rect(a, cx - 13, cy - 8, 26, 26, c);
    for (int i = -1; i <= 1; i++)
        ui_rect(a, cx + i * 7 - 1, cy - 4, 3, 18, bg);
}

// Folder with arrow (move)
static void icon_move(struct app *a, int cx, int cy, uint32_t c, uint32_t bg)
{
    ui_rect(a, cx - 20, cy - 14, 14, 5, c);
    ui_rect(a, cx - 20, cy - 10, 40, 26, c);
    ui_rect(a, cx - 10, cy + 1, 14, 4, bg);
    for (int j = 0; j < 8; j++)
        ui_rect(a, cx + 4 + j, cy - 5 + j, 1, 16 - 2 * j, bg);
}

// Pencil (rename)
static void icon_pencil(struct app *a, int cx, int cy, uint32_t c)
{
    icon_line(a, cx - 10, cy + 10, cx + 12, cy - 12, 9, c);
    for (int j = 0; j < 7; j++)
        ui_rect(a, cx - 18, cy + 18 - j, 7 - j, 1, c);
}

// Two boxes with ticks (select all)
static void icon_selall(struct app *a, int cx, int cy, uint32_t c, uint32_t bg)
{
    ui_frame(a, cx - 12, cy - 18, 28, 28, 3, c);
    ui_rect(a, cx - 18, cy - 10, 28, 28, bg);
    ui_frame(a, cx - 18, cy - 10, 28, 28, 3, c);
    icon_line(a, cx - 12, cy + 4, cx - 6, cy + 10, 4, c);
    icon_line(a, cx - 6, cy + 10, cx + 5, cy - 3, 4, c);
}

static void draw_sel_header(struct app *a)
{
    uint32_t bg = fb_color(a->fb, 0x1F, 0x5F, 0xB0), btn = fb_color(a->fb, 0x2D, 0x74, 0xD0);
    uint32_t off = fb_color(a->fb, 0x7F, 0xA6, 0xD8);
    ui_rect(a, 0, 0, a->LW, HDR_H, bg);
    int n = sel_count(a), xs[4];
    icon_x(a, 52, 60, 14, 5, a->c_white);
    char buf[64];
    snprintf(buf, sizeof buf, tr(S_N_SELECTED), n);
    draw_text(a, 100, 74, 36, 0xFFFFFF, buf);
    sel_header_geom(a, xs);
    for (int i = 0; i < 4; i++)
        ui_rect(a, xs[i], 25, 80, 70, btn);
    icon_selall(a, xs[0] + 40, 60, a->c_white, btn);
    icon_pencil(a, xs[1] + 40, 60, n == 1 ? a->c_white : off);
    icon_move(a, xs[2] + 40, 60, n > 0 ? a->c_white : off, btn);
    icon_trash(a, xs[3] + 40, 60, n > 0 ? a->c_white : off, btn);
}

static void sel_all_toggle(struct app *a)
{
    int all = 1;
    for (int i = 0; i < a->nent; i++)
        if (a->ent[i].kind != E_CONTINUE && !a->ent[i].selected)
            all = 0;
    for (int i = 0; i < a->nent; i++)
        a->ent[i].selected = a->ent[i].kind != E_CONTINUE && !all;
}

static void sel_header_tap(struct app *a, int x)
{
    int xs[4], n = sel_count(a);
    sel_header_geom(a, xs);
    if (x < 96) {
        a->selmode = 0;
        for (int i = 0; i < a->nent; i++)
            a->ent[i].selected = 0;
    } else if (x >= xs[0] - 8 && x < xs[0] + 88) {
        sel_all_toggle(a);
    } else if (x >= xs[1] - 8 && x < xs[1] + 88 && n == 1) {
        a->sel = *sel_first(a);
        a->sel.thumb = NULL;
        char nm[256];
        snprintf(nm, sizeof nm, "%s", a->sel.name);
        size_t len = strlen(nm);
        (void)len;
        if (a->sel.kind != E_DIR)
            strip_doc_ext(nm);
        open_keyboard(a, KB_RENAME, nm);
    } else if (x >= xs[2] - 8 && x < xs[2] + 88 && n > 0) {
        a->sheet = SH_MOVE;
        snprintf(a->mv_rel, sizeof a->mv_rel, "%s", a->lib_dir);
        a->mv_hl = -1;
        mv_load(a);
    } else if (x >= xs[3] - 8 && x < xs[3] + 88 && n > 0) {
        a->sel = *sel_first(a);
        a->sel.thumb = NULL;
        a->sheet = SH_CONFIRM;
    }
    compose(a);
}

// Long press in the list? (from the main loop, even without events)
static void lib_hold_check(struct app *a)
{
    if (a->view != V_LIB || a->sheet || a->about || a->qs || a->selmode || !a->tap_pending ||
        a->scrolling || a->lib_hl < 0 || now_ms() - a->down_ms < LONG_MS ||
        a->ent[a->lib_hl].kind == E_CONTINUE)
        return;
    for (int i = 0; i < a->nent; i++)
        a->ent[i].selected = 0;
    a->ent[a->lib_hl].selected = 1;
    a->selmode = 1;
    a->tap_pending = 0;
    a->lib_hl = -1;
    compose(a);
}

/* ---------- Power button: screen off/on, clean shutdown ---------- */
//
// Short press: screen off/on (touch is ignored meanwhile).
// Long press (PWR_LONG_MS): "Power off?" dialog.
// Power off: save the page, sync, unmount SD card and /data, then cut the power.

#define PWR_LONG_MS 800

static void pw_geom(struct app *a, int *x, int *y, int *w, int *h)
{
    *h = 260;
    card_geom(a, *h, x, y, w);
}

static void draw_power_dialog(struct app *a)
{
    ui_blend(a, 0, 0, a->LW, a->LH, a->c_black, 150);
    int x, y, w, h;
    pw_geom(a, &x, &y, &w, &h);
    ui_rect(a, x, y, w, h, a->c_panel);
    // Power icon: ring with a gap at the top and a bar
    int cx = x + 60, cy = y + 70;
    ui_disc(a, cx, cy, 22, a->c_white);
    ui_disc(a, cx, cy, 17, a->c_panel);
    ui_rect(a, cx - 8, cy - 24, 16, 16, a->c_panel);
    ui_rect(a, cx - 2, cy - 26, 5, 24, a->c_white);
    draw_text(a, x + 105, y + 82, 36, 0xFFFFFF, tr(S_POWER_Q));
    int bw = (w - 80) / 2;
    draw_button(a, x + 30, y + h - 100, bw, 70, tr(S_CANCEL), 28);
    ui_rect(a, x + 50 + bw, y + h - 100, bw, 70, fb_color(a->fb, 0xC0, 0x39, 0x2B));
    float tw = text_width(a, tr(S_POWER_OFF), 28);
    draw_text(a, x + 50 + bw + (bw - tw) / 2, y + h - 55, 28, 0xFFFFFF, tr(S_POWER_OFF));
}

static int ed_save(struct app *a);

static void do_shutdown(struct app *a)
{
    ui_rect(a, 0, 0, a->LW, a->LH, a->c_black);
    draw_centered(a, a->LH / 2, 34, 0xDDDDDD, tr(S_SHUTTING));
    fb_show(a->fb);
    log_msg("<6>pixi: ausschalten\n");
    if (a->view == V_READER && a->sheet == SH_EDIT && a->ed_dirty)
        ed_save(a);
    if (a->view == V_READER)
        save_last_page(a);
    {
        struct au_status as;
        audio_status(&as);
        if (audio_active(&as))
            save_audio_pos(as.path, as.pos_ms, as.len_ms);
        audio_stop_wait();
        if (rec.running)
            rec_stop(0);
    }
    if (!is_pid1)
        return;
    if (usb_active) {
        sysfs_write(usb_lun, "");
        sysfs_write(USB_DIR "/enable", "0");
    }
    sync();
    if (sd_name[0] && umount(SD_MOUNT) != 0)
        umount2(SD_MOUNT, MNT_DETACH);
    if (umount("/data") != 0)
        umount2("/data", MNT_DETACH);
    sync();
    usleep(300 * 1000);
    write_sysfs(BACKLIGHT, "0");
    reboot(RB_POWER_OFF);
}

// Tap while the dialog is open
static void power_tap(struct app *a, int x, int y)
{
    int cx, cy, w, h;
    pw_geom(a, &cx, &cy, &w, &h);
    int bw = (w - 80) / 2;
    a->pw_ask = 0;
    if (y >= cy + h - 100 && y < cy + h - 30 && x >= cx + 50 + bw && x < cx + 50 + 2 * bw) {
        do_shutdown(a);
        return;
    }
    compose(a);
}

static void screen_set(struct app *a, int on)
{
    a->screen_off = !on;
    if (on) {
        set_brightness(a, a->brightness);
        compose(a);
    } else {
        write_sysfs(BACKLIGHT, "0");
        struct au_status s;
        audio_status(&s);
        if (a->view == V_VIDEO && s.state == A_PLAY) {
            audio_cmd(AC_TOGGLE, NULL, 0);
            save_audio_pos(s.path, s.pos_ms, s.len_ms);
        }
    }
}

/* ===================================================================== */
/*  Editing TXT files                                                   */
/* ===================================================================== */
//
// Small editor of its own (MuPDF can only display): text in memory, wrapped and
// drawn here. Saved as UTF-8; Windows line endings (CRLF) are preserved.

#define ED_SIZE    28
#define ED_LINE    38
#define ED_MARGIN  24
#define ED_MAX     (512 * 1024)

static float ed_adv_cache[0x2100];

static float ed_adv(struct app *a, int c)
{
    if (c >= 0 && c < 0x2100 && ed_adv_cache[c] > 0)
        return ed_adv_cache[c];
    int gid = fz_encode_character(a->ctx, a->font, c);
    float w = fz_advance_glyph(a->ctx, a->font, gid, 0) * ED_SIZE;
    if (w <= 0) w = ED_SIZE * 0.5f;
    if (c >= 0 && c < 0x2100)
        ed_adv_cache[c] = w;
    return w;
}

static int ed_text_top(struct app *a) { (void)a; return HDR_H; }
static int ed_text_bottom(struct app *a) { int kh; return kb_top(a, &kh) - 8; }
static int ed_visible_lines(struct app *a) { return (ed_text_bottom(a) - ed_text_top(a) - 16) / ED_LINE; }

// Compute line starts (wrap at spaces, hard breaks at '\n')
static void ed_layout(struct app *a)
{
    float maxw = a->LW - 2 * ED_MARGIN;
    a->ed_nlines = 0;
    int start = 0, last_space = -1, i = 0;
    float w = 0;
    #define PUSH(pos) do { if (a->ed_nlines == a->ed_lcap) { a->ed_lcap = a->ed_lcap ? a->ed_lcap * 2 : 256; \
        a->ed_lines = realloc(a->ed_lines, a->ed_lcap * sizeof(int)); } a->ed_lines[a->ed_nlines++] = (pos); } while (0)
    PUSH(0);
    while (i < a->ed_len) {
        int c, n = fz_chartorune(&c, a->ed_buf + i);
        if (c == '\n') {
            i += n;
            PUSH(i);
            start = i; last_space = -1; w = 0;
            continue;
        }
        float cw = ed_adv(a, c);
        if (w + cw > maxw && i > start) {
            int brk = last_space > start ? last_space : i;
            PUSH(brk);
            start = brk; last_space = -1; w = 0;
            for (int j = brk; j < i; ) {
                int cc, nn = fz_chartorune(&cc, a->ed_buf + j);
                w += ed_adv(a, cc);
                j += nn;
            }
        }
        w += cw;
        i += n;
        if (c == ' ')
            last_space = i;
    }
    #undef PUSH
}

static int ed_line_of(struct app *a, int pos)
{
    int lo = 0, hi = a->ed_nlines - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (a->ed_lines[mid] <= pos) lo = mid; else hi = mid - 1;
    }
    return lo;
}

static int ed_line_end(struct app *a, int l)
{
    int e = l + 1 < a->ed_nlines ? a->ed_lines[l + 1] : a->ed_len;
    if (e > a->ed_lines[l] && a->ed_buf[e - 1] == '\n')
        e--;
    return e;
}

static float ed_xof(struct app *a, int l, int pos)
{
    float w = 0;
    for (int j = a->ed_lines[l]; j < pos && j < a->ed_len; ) {
        int c, n = fz_chartorune(&c, a->ed_buf + j);
        if (c == '\n') break;
        w += ed_adv(a, c);
        j += n;
    }
    return w;
}

// Keep the cursor visible
static void ed_scroll_to_cursor(struct app *a)
{
    int l = ed_line_of(a, a->ed_cur), vis = ed_visible_lines(a);
    if (l < a->ed_top) a->ed_top = l;
    if (l >= a->ed_top + vis) a->ed_top = l - vis + 1;
    if (a->ed_top < 0) a->ed_top = 0;
}

// Load a file: UTF-8 expected; invalid bytes are read as Latin-1/Windows-1252
static int ed_load(struct app *a, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0 || sz > ED_MAX) {
        fclose(f);
        snprintf(a->toast, sizeof a->toast, "%s", tr(S_TOO_BIG));
        return 0;
    }
    unsigned char *raw = malloc(sz + 1);
    if (!raw || fread(raw, 1, sz, f) != (size_t)sz) {
        free(raw);
        fclose(f);
        return 0;
    }
    fclose(f);
    long start = sz >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF ? 3 : 0;
    a->ed_bom = start == 3;
    a->ed_cap = sz * 2 + 4096;
    free(a->ed_buf);
    a->ed_buf = malloc(a->ed_cap);
    a->ed_len = 0;
    a->ed_crlf = 0;
    for (long i = start; i < sz; ) {
        unsigned char c = raw[i];
        if (c == '\r') {
            if (i + 1 < sz && raw[i + 1] == '\n') a->ed_crlf = 1;
            i++;
            continue;
        }
        int n = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        int ok = n > 0 && i + n <= sz;
        for (int k = 1; ok && k < n; k++)
            ok = (raw[i + k] & 0xC0) == 0x80;
        if (ok) {
            memcpy(a->ed_buf + a->ed_len, raw + i, n);
            a->ed_len += n;
            i += n;
        } else {
            a->ed_buf[a->ed_len++] = 0xC0 | (c >> 6);
            a->ed_buf[a->ed_len++] = 0x80 | (c & 0x3F);
            i++;
        }
    }
    free(raw);
    a->ed_buf[a->ed_len] = 0;
    return 1;
}

static int ed_save(struct app *a)
{
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.tmp", a->path);
    FILE *f = fopen(tmp, "wb");
    if (!f)
        return 0;
    int ok = 1;
    if (a->ed_bom)
        ok &= fwrite("\xEF\xBB\xBF", 1, 3, f) == 3;
    for (int i = 0; i < a->ed_len && ok; i++) {
        if (a->ed_buf[i] == '\n' && a->ed_crlf)
            ok &= fputc('\r', f) != EOF;
        ok &= fputc(a->ed_buf[i], f) != EOF;
    }
    ok &= fflush(f) == 0;
    fsync(fileno(f));
    ok &= fclose(f) == 0;
    if (!ok || rename(tmp, a->path) != 0) {
        unlink(tmp);
        return 0;
    }
    sync();
    return 1;
}

static void ed_insert(struct app *a, const char *s)
{
    int n = strlen(s);
    if (a->ed_len + n + 1 >= a->ed_cap) {
        a->ed_cap = a->ed_cap * 2 + n;
        a->ed_buf = realloc(a->ed_buf, a->ed_cap);
    }
    memmove(a->ed_buf + a->ed_cur + n, a->ed_buf + a->ed_cur, a->ed_len - a->ed_cur + 1);
    memcpy(a->ed_buf + a->ed_cur, s, n);
    a->ed_len += n;
    a->ed_cur += n;
    a->ed_dirty = 1;
}

static int ed_has_sel(struct app *a)
{
    return a->ed_sel >= 0 && a->ed_sel != a->ed_cur;
}

static void ed_sel_range(struct app *a, int *s0, int *s1)
{
    *s0 = a->ed_sel < a->ed_cur ? a->ed_sel : a->ed_cur;
    *s1 = a->ed_sel < a->ed_cur ? a->ed_cur : a->ed_sel;
}

// Delete the selected text, cursor to its start
static void ed_del_sel(struct app *a)
{
    int s0, s1;
    ed_sel_range(a, &s0, &s1);
    memmove(a->ed_buf + s0, a->ed_buf + s1, a->ed_len - s1 + 1);
    a->ed_len -= s1 - s0;
    a->ed_cur = s0;
    a->ed_sel = -1;
    a->ed_dirty = 1;
}

static int ed_wordch(unsigned char c)
{
    return isalnum(c) || c == '_' || c >= 0x80;
}

// Clipboard (memory only, shared by all notes until power-off)
static char *clip_buf;

static void ed_copy(struct app *a)
{
    int s0, s1;
    ed_sel_range(a, &s0, &s1);
    free(clip_buf);
    clip_buf = malloc(s1 - s0 + 1);
    if (clip_buf) {
        memcpy(clip_buf, a->ed_buf + s0, s1 - s0);
        clip_buf[s1 - s0] = 0;
    }
}

static void ed_insert(struct app *a, const char *s);

static void ed_backspace(struct app *a)
{
    if (a->ed_cur == 0)
        return;
    int st = a->ed_cur - 1;
    while (st > 0 && (a->ed_buf[st] & 0xC0) == 0x80) st--;
    memmove(a->ed_buf + st, a->ed_buf + a->ed_cur, a->ed_len - a->ed_cur + 1);
    a->ed_len -= a->ed_cur - st;
    a->ed_cur = st;
    a->ed_dirty = 1;
}

static void start_edit(struct app *a)
{
    save_last_page(a);
    if (!ed_load(a, a->path)) {
        if (!a->toast[0])
            fail_toast(a);
        return;
    }
    a->menu = 0;
    a->sheet = SH_EDIT;
    a->kb_purpose = KB_EDIT;
    a->ed_sel = -1;
    a->ed_pmenu = 0;
    a->kb_shift = 0;
    a->kb_sym = 0;
    a->kb_hl = -1;
    a->ed_cur = 0;
    a->ed_top = 0;
    a->ed_dirty = 0;
    a->ed_cancel_armed = 0;
    a->ed_new = 0;
    ed_layout(a);
}

static void end_edit(struct app *a, int save)
{
    int write = save && (a->ed_dirty || a->ed_new);
    if (write && !ed_save(a)) {
        fail_toast(a);
        compose(a);
        return;
    }
    a->sheet = SH_NONE;
    a->kb_purpose = KB_NEWDIR;
    char path[512];
    snprintf(path, sizeof path, "%s", a->path);
    if (a->ed_new && !write) {
        a->ed_new = 0;
        go_library(a);
        return;
    }
    a->ed_new = 0;
    if (write && !open_book(a, path)) {
        go_library(a);
        return;
    }
    compose(a);
}

// "+" -> note: enter a name, then an empty editor; the file is created on first save
static void do_new_note(struct app *a, const char *name)
{
    char fn[300], dir[1024], path[1400];
    snprintf(fn, sizeof fn, "%s.txt", name);
    if (name_exists_anywhere(a->lib_dir, fn)) {
        snprintf(a->toast, sizeof a->toast, "%s", tr(S_EXISTS));
        sheet_close(a, 0);
        return;
    }
    join(dir, sizeof dir, new_root(), a->lib_dir, NULL);
    mkdir_p(dir);
    snprintf(path, sizeof path, "%s/%s", dir, fn);
    if (strlen(path) >= sizeof a->path) {
        sheet_close(a, 0);
        return;
    }
    close_book(a);
    snprintf(a->path, sizeof a->path, "%s", path);
    a->view = V_READER;
    a->reflow = 0;
    a->pages = 0;
    free(a->ed_buf);
    a->ed_cap = 4096;
    a->ed_buf = malloc(a->ed_cap);
    a->ed_buf[0] = 0;
    a->ed_len = 0;
    a->ed_bom = 0;
    a->ed_crlf = 0;
    a->ed_new = 1;
    a->menu = 0;
    a->sheet = SH_EDIT;
    a->kb_purpose = KB_EDIT;
    a->ed_sel = -1;
    a->ed_pmenu = 0;
    a->kb_shift = 1;
    a->kb_sym = 0;
    a->kb_hl = -1;
    a->ed_cur = 0;
    a->ed_top = 0;
    a->ed_dirty = 0;
    a->ed_cancel_armed = 0;
    ed_layout(a);
    compose(a);
}

// Key press in the editor (forwarded by kb_press)
static void ed_key(struct app *a, const struct key *k)
{
    a->ed_cancel_armed = k->code == K_CANCEL ? a->ed_cancel_armed : 0;
    a->ed_pmenu = 0;
    if (ed_has_sel(a)) {
        int c = k->code;
        if (c == K_CHAR || c == K_SPACE || c == K_ENTER) {
            ed_del_sel(a);
        } else if (c == K_BS) {
            ed_del_sel(a);
            ed_layout(a);
            ed_scroll_to_cursor(a);
            return;
        } else if (c == K_LEFT || c == K_RIGHT) {
            int s0, s1;
            ed_sel_range(a, &s0, &s1);
            a->ed_cur = c == K_LEFT ? s0 : s1;
            a->ed_sel = -1;
            ed_scroll_to_cursor(a);
            return;
        }
    } else {
        a->ed_sel = -1;
    }
    switch (k->code) {
    case K_CHAR:
        ed_insert(a, k->label);
        a->kb_shift = 0;
        break;
    case K_SPACE:
        ed_insert(a, " ");
        break;
    case K_ENTER:
        ed_insert(a, "\n");
        break;
    case K_BS:
        ed_backspace(a);
        break;
    case K_LEFT:
        if (a->ed_cur > 0) {
            a->ed_cur--;
            while (a->ed_cur > 0 && (a->ed_buf[a->ed_cur] & 0xC0) == 0x80) a->ed_cur--;
        }
        break;
    case K_RIGHT:
        if (a->ed_cur < a->ed_len) {
            a->ed_cur++;
            while (a->ed_cur < a->ed_len && (a->ed_buf[a->ed_cur] & 0xC0) == 0x80) a->ed_cur++;
        }
        break;
    case K_SHIFT:
        a->kb_shift = !a->kb_shift;
        break;
    case K_SYM:
        a->kb_sym = !a->kb_sym;
        break;
    case K_OK:
        end_edit(a, 1);
        return;
    case K_CANCEL:
        if (!a->ed_dirty || a->ed_cancel_armed) {
            end_edit(a, 0);
            return;
        }
        a->ed_cancel_armed = 1;
        break;
    }
    ed_layout(a);
    ed_scroll_to_cursor(a);
}

// Bubble above the selection or cursor: copy / cut / paste / select all
#define BUB_H 66
static int ed_bubble(struct app *a, int *ids, int *bx, int *bw, int *by)
{
    if (a->ed_drag || a->ed_seldrag)
        return 0;
    int n = 0;
    if (ed_has_sel(a)) {
        ids[n++] = S_COPY;
        ids[n++] = S_CUT;
        if (clip_buf && clip_buf[0]) ids[n++] = S_PASTE;
    } else if (a->ed_pmenu) {
        if (clip_buf && clip_buf[0]) ids[n++] = S_PASTE;
        if (a->ed_len > 0) ids[n++] = S_SELECT_ALL;
    }
    if (!n)
        return 0;
    int s0 = a->ed_cur, s1 = a->ed_cur;
    if (ed_has_sel(a))
        ed_sel_range(a, &s0, &s1);
    int l0 = ed_line_of(a, s0), l1 = ed_line_of(a, s1), vis = ed_visible_lines(a);
    int top = ed_text_top(a);
    int ly = top + 16 + (l0 - a->ed_top) * ED_LINE;
    int y = ly - BUB_H - 22;
    if (l0 < a->ed_top || y < top)
        y = top + 16 + (l1 - a->ed_top + 1) * ED_LINE + 22;
    if (l1 >= a->ed_top + vis && (l0 < a->ed_top || y < top))
        y = top + 10;
    if (y + BUB_H > ed_text_bottom(a))
        y = ed_text_bottom(a) - BUB_H - 10;
    int w = 0;
    for (int i = 0; i < n; i++) {
        bw[i] = (int)text_width(a, tr(ids[i]), 26) + 44;
        w += bw[i];
    }
    int cx = ED_MARGIN + (int)ed_xof(a, l0 >= a->ed_top ? l0 : a->ed_top, s0 >= a->ed_lines[l0 >= a->ed_top ? l0 : a->ed_top] ? s0 : 0);
    int x = cx - w / 2;
    if (x < 20) x = 20;
    if (x + w > a->LW - 20) x = a->LW - 20 - w;
    for (int i = 0; i < n; i++) {
        bx[i] = x;
        x += bw[i];
    }
    *by = y;
    return n;
}

static void ed_draw_bubble(struct app *a)
{
    int ids[4], bx[4], bw[4], by;
    int n = ed_bubble(a, ids, bx, bw, &by);
    if (!n)
        return;
    ui_rect(a, bx[0], by, bx[n - 1] + bw[n - 1] - bx[0], BUB_H, a->c_panel);
    for (int i = 0; i < n; i++) {
        if (i)
            ui_rect(a, bx[i], by + 14, 2, BUB_H - 28, a->c_button);
        draw_text(a, bx[i] + 22, by + BUB_H / 2 + 9, 26, 0xFFFFFF, tr(ids[i]));
    }
}

// Tap on the bubble? 1 = handled
static int ed_bubble_tap(struct app *a, int x, int y)
{
    int ids[4], bx[4], bw[4], by;
    int n = ed_bubble(a, ids, bx, bw, &by);
    if (!n || y < by || y >= by + BUB_H || x < bx[0] || x >= bx[n - 1] + bw[n - 1])
        return 0;
    for (int i = 0; i < n; i++) {
        if (x < bx[i] || x >= bx[i] + bw[i])
            continue;
        if (ids[i] == S_COPY) {
            ed_copy(a);
            int s0, s1;
            ed_sel_range(a, &s0, &s1);
            a->ed_cur = s1;
            a->ed_sel = -1;
        } else if (ids[i] == S_CUT) {
            ed_copy(a);
            ed_del_sel(a);
        } else if (ids[i] == S_PASTE) {
            if (ed_has_sel(a))
                ed_del_sel(a);
            ed_insert(a, clip_buf);
        } else if (ids[i] == S_SELECT_ALL) {
            a->ed_sel = 0;
            a->ed_cur = a->ed_len;
        }
    }
    a->ed_pmenu = 0;
    ed_layout(a);
    ed_scroll_to_cursor(a);
    compose(a);
    return 1;
}

static void draw_editor(struct app *a)
{
    int top = ed_text_top(a), bottom = ed_text_bottom(a);
    ui_rect(a, 0, 0, a->LW, a->LH, a->c_white);
    int vis = ed_visible_lines(a), cl = ed_line_of(a, a->ed_cur);
    char line[2048];
    for (int k = 0; k <= vis && a->ed_top + k < a->ed_nlines; k++) {
        int l = a->ed_top + k, s0 = a->ed_lines[l], e = ed_line_end(a, l), n = e - s0;
        int base = top + 16 + (k + 1) * ED_LINE - 10;
        if (base > bottom)
            break;
        if (n > (int)sizeof line - 1) n = sizeof line - 1;
        memcpy(line, a->ed_buf + s0, n);
        line[n] = 0;
        int sel = ed_has_sel(a), ss = 0, se = 0;
        if (sel)
            ed_sel_range(a, &ss, &se);
        if (sel && ss <= e && se > s0) {
            int p0 = ss > s0 ? ss : s0, p1 = se < e ? se : e;
            int x0 = ED_MARGIN + (int)ed_xof(a, l, p0), x1 = ED_MARGIN + (int)ed_xof(a, l, p1);
            if (se > e)
                x1 += 10;
            if (x1 > x0)
                ui_rect(a, x0, base - ED_SIZE + 2, x1 - x0, ED_SIZE + 8, fb_color(a->fb, 0xBB, 0xD6, 0xF7));
        }
        draw_text(a, ED_MARGIN, base, ED_SIZE, 0x1A1A1A, line);
        if (sel) {
            for (int h = 0; h < 2; h++) {
                int p = h ? se : ss;
                if (ed_line_of(a, p) != l || (h && p == s0 && l > 0 && p > ss && ed_line_of(a, p - 1) != l))
                    continue;
                int hx = ED_MARGIN + (int)ed_xof(a, l, p);
                ui_rect(a, hx - 1, base - ED_SIZE + 2, 3, ED_SIZE + 8, a->c_blue);
                ui_disc(a, hx, h ? base + 12 : base - ED_SIZE - 2, 7, a->c_blue);
            }
        } else if (l == cl) {
            ui_rect(a, ED_MARGIN + (int)ed_xof(a, l, a->ed_cur), base - ED_SIZE + 2, 3, ED_SIZE + 6, a->c_blue);
        }
    }
    // Scroll indicator
    if (a->ed_nlines > vis) {
        int h = (bottom - top) * vis / a->ed_nlines, range = a->ed_nlines - vis;
        int y = top + (bottom - top - h) * (a->ed_top > range ? range : a->ed_top) / range;
        ui_rect(a, a->LW - 8, y, 5, h, a->c_grey);
    }
    ed_draw_bubble(a);
    // Header
    ui_rect(a, 0, 0, a->LW, HDR_H, a->c_panel);
    ui_rect(a, 0, HDR_H - 3, a->LW, 3, a->c_blue);
    icon_pencil(a, 50, 60, a->c_white);
    char title[400], t2[300];
    book_title(a, t2, sizeof t2, 34, a->LW - 140);
    snprintf(title, sizeof title, "%s%s", t2, a->ed_dirty ? " *" : "");
    if (a->ed_cancel_armed)
        draw_text(a, 95, 72, 28, 0xFF8070, tr(S_DISCARD_HINT));
    else
        draw_text(a, 95, 72, 34, 0xFFFFFF, title);
    // Keyboard
    int kh, kt = kb_top(a, &kh);
    ui_rect(a, 0, kt - 8, a->LW, a->LH - kt + 8, a->c_panel);
    draw_keys(a);
}

// Tap in the text: cursor to this position
static void ed_place_cursor(struct app *a, int x, int y)
{
    int k = (y - ed_text_top(a) - 16) / ED_LINE;
    int l = a->ed_top + (k < 0 ? 0 : k);
    if (l >= a->ed_nlines) l = a->ed_nlines - 1;
    int pos = a->ed_lines[l], e = ed_line_end(a, l);
    float w = 0, target = x - ED_MARGIN;
    while (pos < e) {
        int c, n = fz_chartorune(&c, a->ed_buf + pos);
        float cw = ed_adv(a, c);
        if (w + cw / 2 > target) break;
        w += cw;
        pos += n;
    }
    a->ed_cur = pos;
    a->ed_cancel_armed = 0;
}

static void ed_down(struct app *a, int x, int y)
{
    if (y >= ed_text_bottom(a)) {
        a->tap_pending = 0;
        kb_press(a, x, y);
        return;
    }
    a->ed_drag = 0;
    a->ed_seldrag = 0;
    if (ed_bubble_tap(a, x, y)) {
        a->tap_pending = 0;
        return;
    }
    a->down_x = x;
    a->down_y = y;
    a->down_scroll = a->ed_top;
    a->scrolling = 0;
    a->tap_pending = y >= ed_text_top(a);
    a->down_ms = now_ms();
    a->ed_tap_on_cursor = 0;
    // Finger on the cursor or a selection end -> drag instead of scroll
    for (int h = 0; h < 2 && a->tap_pending && !a->ed_drag; h++) {
        if (h && !ed_has_sel(a))
            break;
        int p = h ? a->ed_sel : a->ed_cur;
        int cl = ed_line_of(a, p);
        if (cl < a->ed_top || cl >= a->ed_top + ed_visible_lines(a))
            continue;
        int cx = ED_MARGIN + (int)ed_xof(a, cl, p);
        int cy = ed_text_top(a) + 16 + (cl - a->ed_top) * ED_LINE;
        if (abs(x - cx) < 45 && y >= cy - 15 && y < cy + ED_LINE + 40) {
            a->ed_drag = 1;
            a->ed_tap_on_cursor = !ed_has_sel(a);
            if (h) {
                int t = a->ed_sel;
                a->ed_sel = a->ed_cur;
                a->ed_cur = t;
            }
        }
    }
    if (a->ed_drag)
        compose(a);
}

// Long press in the text: select a word; dragging extends the selection
static void ed_hold_check(struct app *a)
{
    if (a->view != V_READER || a->sheet != SH_EDIT || !a->tap_pending || a->scrolling ||
        a->down_y < ed_text_top(a) || a->down_y >= ed_text_bottom(a) || now_ms() - a->down_ms < LONG_MS)
        return;
    ed_place_cursor(a, a->down_x, a->down_y);
    int s0 = a->ed_cur, s1 = a->ed_cur;
    while (s0 > 0 && ed_wordch(a->ed_buf[s0 - 1])) s0--;
    while (s1 < a->ed_len && ed_wordch(a->ed_buf[s1])) s1++;
    if (s0 == s1 && s1 < a->ed_len && a->ed_buf[s1] != '\n') {
        s1++;
        while (s1 < a->ed_len && (a->ed_buf[s1] & 0xC0) == 0x80) s1++;
    }
    a->tap_pending = 0;
    a->ed_pmenu = 0;
    if (s0 == s1) {
        a->ed_sel = -1;
        a->ed_pmenu = 1;
        compose(a);
        return;
    }
    a->ed_sel = s0;
    a->ed_cur = s1;
    a->ed_ws = s0;
    a->ed_we = s1;
    a->ed_seldrag = 1;
    a->ed_drag = 1;
    compose(a);
}

static int ed_move(struct app *a, int x, int y)
{
    if (a->ed_drag && a->tap_pending && !a->ed_seldrag &&
        abs(x - a->down_x) <= SCROLL_SLOP && abs(y - a->down_y) <= SCROLL_SLOP)
        return 0;
    if (a->ed_drag) {
        int top = ed_text_top(a), bottom = ed_text_bottom(a);
        int maxtop = a->ed_nlines - ed_visible_lines(a);
        int otop = a->ed_top, ocur = a->ed_cur;
        if (y > bottom - ED_LINE / 2 && a->ed_top < maxtop)
            a->ed_top++;
        else if (y < top + ED_LINE / 2 && a->ed_top > 0)
            a->ed_top--;
        int yy = y < top ? top : y > bottom - 1 ? bottom - 1 : y;
        int osel = a->ed_sel;
        ed_place_cursor(a, x, yy);
        if (a->ed_seldrag) {
            int p = a->ed_cur;
            if (p >= a->ed_ws) {
                a->ed_sel = a->ed_ws;
                a->ed_cur = p > a->ed_we ? p : a->ed_we;
            } else {
                a->ed_sel = a->ed_we;
                a->ed_cur = p;
            }
        }
        a->tap_pending = 0;
        a->ed_tap_on_cursor = 0;
        a->ed_pmenu = 0;
        return a->ed_cur != ocur || a->ed_top != otop || a->ed_sel != osel;
    }
    if (!a->tap_pending)
        return 0;
    int dy = y - a->down_y;
    if (!a->scrolling && abs(dy) > SCROLL_SLOP)
        a->scrolling = 1;
    if (!a->scrolling)
        return 0;
    int maxtop = a->ed_nlines - ed_visible_lines(a);
    int t = a->down_scroll - dy / ED_LINE;
    if (t > maxtop) t = maxtop;
    if (t < 0) t = 0;
    if (t == a->ed_top)
        return 0;
    a->ed_top = t;
    return 1;
}

static void ed_up(struct app *a)
{
    if (a->kb_hl >= 0) {
        a->kb_hl = -1;
        compose(a);
    }
    a->ed_seldrag = 0;
    if (a->ed_drag) {
        a->ed_drag = 0;
        if (!a->tap_pending) {
            compose(a);
            return;
        }
    }
    if (!a->tap_pending)
        return;
    a->tap_pending = 0;
    if (!a->scrolling) {
        int was_on = a->ed_tap_on_cursor;
        a->ed_sel = -1;
        ed_place_cursor(a, a->down_x, a->down_y);
        a->ed_pmenu = was_on ? !a->ed_pmenu : 0;
    }
    a->scrolling = 0;
    compose(a);
}

/* ---------- Touch in the library ---------- */

static float slider_frac(struct app *a, int x);

static int lib_row_at(struct app *a, int y)
{
    if (y < HDR_H || y >= lib_bottom(a))
        return -1;
    int i = (y - HDR_H + a->lib_scroll) / ROW_H;
    return i < a->nent ? i : -1;
}

static void lib_down(struct app *a, int x, int y)
{
    a->toast[0] = 0;
    a->down_ms = now_ms();
    if (a->sheet) {
        sheet_down(a, x, y);
        return;
    }
    if (a->qs && y >= HDR_H) {
        int bw = qs_bw(a), b = -1;
        for (int k = 0; k < 4; k++)
            if (x >= qs_bx(a, k) && x < qs_bx(a, k) + bw)
                b = k;
        if (y < HDR_H + 115 && x >= SLIDER_X0 - 40) {
            a->drag = DRAG_BRIGHT;
            set_brightness(a, 10 + (int)(slider_frac(a, x) * 245));
        } else if (y >= HDR_H + 115 && y < HDR_H + QS_H && b == 0) {
            cur_lang = (cur_lang + 1) % LANG_COUNT;
            write_int_file(LANG_FILE, cur_lang);
        } else if (y >= HDR_H + 115 && y < HDR_H + QS_H && b == 1) {
            a->tap_pending = 0;
            toggle_rotation(a);
            return;
        } else if (y >= HDR_H + 115 && y < HDR_H + QS_H && b == 3) {
            a->qs = 0;
            a->tap_pending = 0;
            if (usb_start(a)) {
                a->sheet = SH_USB;
                a->usb_last_state[0] = 0;
            }
            compose(a);
            return;
        } else if (y >= HDR_H + 115 && y < HDR_H + QS_H && b == 2) {
            a->qs = 0;
            a->tap_pending = 0;
            open_search(a);
            compose(a);
            return;
        } else if (y >= HDR_H + QS_H) {
            a->qs = 0;
        }
        a->tap_pending = 0;
        compose(a);
        return;
    }
    a->down_x = x;
    a->down_y = y;
    a->down_scroll = a->lib_scroll;
    a->scrolling = 0;
    a->tap_pending = 1;
    a->lib_hl = lib_row_at(a, y);
    if (a->lib_hl >= 0)
        compose(a);
}

static int lib_move(struct app *a, int x, int y)
{
    if (a->sheet)
        return sheet_move(a, x, y);
    if (a->drag == DRAG_BRIGHT) {
        int b = 10 + (int)(slider_frac(a, x) * 245);
        if (b == a->brightness)
            return 0;
        set_brightness(a, b);
        return 1;
    }
    if (!a->tap_pending || a->down_y >= lib_bottom(a))
        return 0;
    int dy = y - a->down_y;
    if (!a->scrolling && (abs(dy) > SCROLL_SLOP || abs(x - a->down_x) > SCROLL_SLOP)) {
        a->scrolling = 1;
        a->lib_hl = -1;
    }
    if (!a->scrolling)
        return 0;
    int old = a->lib_scroll;
    a->lib_scroll = a->down_scroll - dy;
    lib_clamp_scroll(a);
    return a->lib_scroll != old;
}

static void lib_up(struct app *a)
{
    if (a->sheet) {
        sheet_up(a);
        return;
    }
    if (a->drag == DRAG_BRIGHT) {
        a->drag = DRAG_NONE;
        write_int_file(BRIGHT_FILE, a->brightness);
        return;
    }
    if (!a->tap_pending)
        return;
    a->tap_pending = 0;
    int was_scroll = a->scrolling;
    a->scrolling = 0;
    a->lib_hl = -1;
    if (was_scroll) {
        compose(a);
        return;
    }
    int x = a->down_x, y = a->down_y;

    if (a->selmode) {
        if (y < HDR_H) {
            sel_header_tap(a, x);
            return;
        }
        int i = lib_row_at(a, y);
        if (i >= 0 && a->ent[i].kind != E_CONTINUE)
            a->ent[i].selected = !a->ent[i].selected;
        compose(a);
        return;
    }

    if (y >= lib_bottom(a) && !a->qs) {
        struct au_status as;
        audio_status(&as);
        if (x >= a->LW - 92) {
            save_audio_pos(as.path, as.pos_ms, as.len_ms);
            audio_cmd(AC_STOP, NULL, 0);
            pthread_mutex_lock(&au.m);
            au.state = A_STOP;
            au.path[0] = 0;
            pthread_mutex_unlock(&au.m);
            lib_clamp_scroll(a);
        } else if (x >= a->LW - 195) {
            audio_cmd(AC_TOGGLE, NULL, 0);
            if (as.state == A_PLAY)
                save_audio_pos(as.path, as.pos_ms, as.len_ms);
        } else if (x >= a->LW - 300) {
            au_repeat = !repeat_on();
            write_int_file(REPEAT_FILE, au_repeat);
        } else {
            snprintf(a->pl_path, sizeof a->pl_path, "%s", as.path);
            a->view = V_PLAYER;
            a->pl_drag = 0;
        }
        compose(a);
        return;
    }
    if (y < HDR_H) {
        int sun_x, about_x;
        lib_header_geom(a, &sun_x, &about_x);
        if (x >= about_x) {
            a->about = 1;
            a->qs = 0;
        } else if (x >= sun_x - 8 && x < sun_x + 88) {
            a->qs = !a->qs;
        } else if (x >= plus_x(a) - 8 && x < plus_x(a) + 88) {
            a->qs = 0;
            a->sheet = SH_NEWCHOICE;
        } else if (x < 200 && a->lib_dir[0]) {
            char *s = strrchr(a->lib_dir, '/');
            if (s) *s = 0; else a->lib_dir[0] = 0;
            a->lib_scroll = 0;
            a->qs = 0;
            lib_load(a);
        }
        compose(a);
        return;
    }

    int i = lib_row_at(a, y);
    if (i < 0) {
        compose(a);
        return;
    }
    struct entry *e = &a->ent[i];
    if (e->kind == E_DIR) {
        snprintf(a->lib_dir, sizeof a->lib_dir, "%s", e->rel);
        a->lib_scroll = 0;
        lib_load(a);
        compose(a);
    } else {
        char path[512];
        snprintf(path, sizeof path, "%s", e->path);
        if (open_entry(a, path)) {
            compose(a);
        } else {
            snprintf(a->toast, sizeof a->toast, "%s", tr(S_OPEN_ERR));
            compose(a);
        }
    }
}

// First start: move PDFs lying directly in /data to /data/books
static void migrate_books(void)
{
    mkdir(lib_root, 0775);
    DIR *d = opendir("/data");
    if (!d)
        return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.' || !(strlen(de->d_name) > 4 && strcasecmp(de->d_name + strlen(de->d_name) - 4, ".pdf") == 0))
            continue;
        char from[512], to[512];
        snprintf(from, sizeof from, "/data/%s", de->d_name);
        snprintf(to, sizeof to, "%s/%s", lib_root, de->d_name);
        struct stat st;
        if (stat(to, &st) == 0)
            continue;
        if (rename(from, to) == 0) {
            pages_rename(from, to);
            log_msg("<6>pixi: %s -> %s\n", from, to);
        }
    }
    closedir(d);
}

/* ---------- Touch logic (all coordinates logical) ---------- */

static float slider_frac(struct app *a, int x)
{
    float f = (float)(x - SLIDER_X0) / (slider_x1(a) - SLIDER_X0);
    return f < 0 ? 0 : f > 1 ? 1 : f;
}

static int on_move(struct app *a, int x, int y);

// Put the cursor in the page number field at the finger position
static void np_cursor_from_x(struct app *a, int x)
{
    int nx0, ny0;
    numpad_origin(a, &nx0, &ny0);
    int len = strlen(a->np_buf), pos = 0;
    float w = 0;
    while (pos < len) {
        char ch[2] = { a->np_buf[pos], 0 };
        float cw = text_width(a, ch, 56);
        if (w + cw / 2 > x - nx0) break;
        w += cw;
        pos++;
    }
    a->np_cur = pos;
}

static void numpad_key(struct app *a, int key)
{
    size_t len = strlen(a->np_buf);
    if (a->np_cur > (int)len) a->np_cur = len;
    if (key == 9) {
        if (a->np_cur > 0) {
            memmove(a->np_buf + a->np_cur - 1, a->np_buf + a->np_cur, len - a->np_cur + 1);
            a->np_cur--;
        }
    } else if (key == 11) {
        int p = atoi(a->np_buf);
        a->numpad = 0;
        a->menu = 0;
        if (p >= 1 && p <= a->pages && p - 1 != a->page)
            go_to_page(a, p - 1);
        else
            compose(a);
        return;
    } else {
        char d = np_keys[key][0];
        if (len < 5 && !(a->np_cur == 0 && d == '0')) {
            memmove(a->np_buf + a->np_cur + 1, a->np_buf + a->np_cur, len - a->np_cur + 1);
            a->np_buf[a->np_cur++] = d;
        }
    }
    compose(a);
}

// Tap on the page: left = back, right = forward, middle = menu
static void tap_action(struct app *a, int x)
{
    if (a->zoom > 1) {
        if (x >= a->LW / 3 && x <= a->LW * 2 / 3) {
            a->menu = 1;
            compose(a);
        }
        return;
    }
    if (x > a->LW * 2 / 3)
        forward(a);
    else if (x < a->LW / 3)
        backward(a);
    else {
        a->menu = 1;
        compose(a);
    }
}

// Finger down
static void power_tap(struct app *a, int x, int y);

static int battery_left(struct app *a)
{
    int cap = read_int_file(BAT_CAP, -1);
    char buf[16];
    if (cap >= 0) snprintf(buf, sizeof buf, "%d %%", cap); else snprintf(buf, sizeof buf, "?");
    return a->LW - 30 - 46 - 5 - 10 - (int)text_width(a, buf, 26);
}

static void on_down(struct app *a, int x, int y)
{
    a->rep_at = 0;
    int y0 = a->LH - menu_h(a), sh = menu_shift(a);

    if (a->pw_ask) {
        power_tap(a, x, y);
        return;
    }
    if (a->about) {
        a->about = 0;
        compose(a);
        return;
    }
    if (a->view == V_LIB) {
        lib_down(a, x, y);
        return;
    }
    if (a->view == V_PLAYER) {
        player_down(a, x, y);
        return;
    }
    if (a->view == V_VIDEO) {
        video_down(a, x, y);
        return;
    }
    if (a->view == V_REC) {
        rec_down(a, x, y);
        return;
    }
    if (a->sheet == SH_EDIT) {
        ed_down(a, x, y);
        return;
    }
    if (a->numpad) {
        int k = numpad_hit(a, x, y);
        int nx0, ny0;
        numpad_origin(a, &nx0, &ny0);
        if (k == -2 && y >= ny0 + 30 && y < ny0 + 120) {
            np_cursor_from_x(a, x);
            a->np_drag = 1;
            compose(a);
        } else if (k >= 0) {
            numpad_key(a, k);
            if (k != 11 && a->numpad) {
                a->rep_at = now_ms() + KREP_DELAY;
                a->rep_kind = 2;
                a->rep_np = k;
            }
        } else if (k == -1) {
            a->numpad = 0;
            compose(a);
        }
        return;
    }
    if (a->menu && y >= y0) {
        if (is_txt(a) && y < y0 + 100) {
            float bw = a->LW - 30 - battery_left(a);
            int ex = edit_btn_x(a, bw);
            if (x >= ex - 10 && x < ex + 90) {
                start_edit(a);
                compose(a);
            }
            return;
        }
        if (!menu_single(a) && y >= y0 + 100 && y < y0 + 190 && x >= SLIDER_X0 - 40) {
            a->drag = DRAG_PAGE;
            a->drag_page = a->page;
        } else if (a->reflow && y >= y0 + 190 && y < y0 + 280 && x >= SLIDER_X0 - 40) {
            a->drag = DRAG_FONT;
            a->drag_em = a->em10;
        } else if (y >= y0 + 190 - sh && y < y0 + 280 - sh && x >= SLIDER_X0 - 40) {
            a->drag = DRAG_BRIGHT;
        } else if (y >= y0 + MENU_BTN_Y - sh - 10) {
            for (int i = 0; i < 3; i++) {
                int bx, bw;
                button_geom(a, i, &bx, &bw);
                if (x < bx || x >= bx + bw)
                    continue;
                if (i == 0) {
                    go_library(a);
                } else if (i == 1 && menu_single(a)) {
                } else if (i == 1) {
                    a->numpad = 1;
                    a->np_buf[0] = 0;
                    a->np_cur = 0;
                    compose(a);
                } else {
                    toggle_rotation(a);
                }
            }
            return;
        }
        // Tap on the bar = slider jumps to that position
        if (a->drag != DRAG_NONE && on_move(a, x, y))
            compose(a);
        return;
    }
    if (a->menu) {
        a->menu = 0;
        compose(a);
        return;
    }
    // Still unknown whether tap, double tap or drag -> decide on release
    a->down_x = x;
    a->down_y = y;
    a->down_scroll = a->scroll;
    a->down_zx = a->zx;
    a->down_zy = a->zy;
    a->scrolling = 0;
    a->tap_pending = 1;
}

// A tap is complete: detect a double tap, otherwise run it after DTAP_MS
static void on_tap(struct app *a, int x, int y)
{
    long t = now_ms();
    if (a->tap_waiting && t - a->tap_ms <= DTAP_MS &&
        abs(x - a->tap_x) < DTAP_DIST && abs(y - a->tap_y) < DTAP_DIST) {
        a->tap_waiting = 0;
        if (a->zoom > 1)
            zoom_out(a);
        else
            zoom_in(a, x, y);
        compose(a);
        return;
    }
    a->tap_waiting = 1;
    a->tap_x = x;
    a->tap_y = y;
    a->tap_ms = t;
}

// From the main loop: run a pending single tap if no second one came
static void tap_timeout(struct app *a)
{
    if (a->tap_waiting && now_ms() - a->tap_ms > DTAP_MS) {
        a->tap_waiting = 0;
        tap_action(a, a->tap_x);
    }
}

// Finger moves: drag a slider or (landscape) scroll the page
static int on_move(struct app *a, int x, int y)
{
    if (a->view == V_LIB)
        return lib_move(a, x, y);
    if (a->view == V_PLAYER)
        return player_move(a, x, y);
    if (a->view == V_VIDEO)
        return video_move(a, x, y);
    if (a->view == V_REC)
        return 0;
    if (a->sheet == SH_EDIT)
        return ed_move(a, x, y);
    if (a->numpad && a->np_drag) {
        int old = a->np_cur;
        np_cursor_from_x(a, x);
        return a->np_cur != old;
    }
    if (a->drag == DRAG_PAGE) {
        int p = (int)(slider_frac(a, x) * (a->pages - 1) + 0.5f);
        if (p != a->drag_page) {
            a->drag_page = p;
            return 1;
        }
    } else if (a->drag == DRAG_FONT) {
        int em = EM_MIN + (int)(slider_frac(a, x) * (EM_MAX - EM_MIN) / 5 + 0.5f) * 5;
        if (em != a->drag_em) {
            a->drag_em = em;
            return 1;
        }
    } else if (a->drag == DRAG_BRIGHT) {
        int b = 10 + (int)(slider_frac(a, x) * 245);
        if (b != a->brightness) {
            set_brightness(a, b);
            return 1;
        }
    } else if (a->tap_pending) {
        int dx = x - a->down_x, dy = y - a->down_y;
        if (!a->scrolling && (abs(dy) > SCROLL_SLOP || abs(dx) > SCROLL_SLOP))
            a->scrolling = 1;
        if (a->scrolling && a->zoom > 1) {
            // Zoomed: pan in both directions
            int ozx = a->zx, ozy = a->zy;
            a->zx = a->down_zx - dx;
            a->zy = a->down_zy - dy;
            clamp_zoom_view(a);
            return a->zx != ozx || a->zy != ozy;
        }
        if (a->scrolling && a->rot) {
            int max_scroll = a->tall_cols - a->W;
            int s = a->down_scroll - dy;
            if (s < 0) s = 0;
            if (s > max_scroll) s = max_scroll;
            if (s != a->scroll) {
                a->scroll = s;
                return 1;
            }
        }
    }
    return 0;
}

// Finger up
static void on_up(struct app *a)
{
    a->rep_at = 0;
    if (a->view == V_LIB) {
        lib_up(a);
        return;
    }
    if (a->view == V_PLAYER) {
        player_up(a);
        return;
    }
    if (a->view == V_VIDEO) {
        video_up(a);
        return;
    }
    if (a->view == V_REC) {
        rec_up(a);
        return;
    }
    if (a->sheet == SH_EDIT) {
        ed_up(a);
        return;
    }
    if (a->np_drag) {
        a->np_drag = 0;
        return;
    }
    if (a->drag == DRAG_PAGE) {
        a->drag = DRAG_NONE;
        if (a->drag_page != a->page)
            go_to_page(a, a->drag_page);
        else
            compose(a);
    } else if (a->drag == DRAG_FONT) {
        a->drag = DRAG_NONE;
        if (a->drag_em != a->em10) {
            a->em10 = a->drag_em;
            write_int_file(FONT_FILE, a->em10);
            reflow_relayout(a);
        }
        compose(a);
    } else if (a->drag == DRAG_BRIGHT) {
        a->drag = DRAG_NONE;
        write_int_file(BRIGHT_FILE, a->brightness);
    } else if (a->tap_pending) {
        a->tap_pending = 0;
        if (!a->scrolling) {
            on_tap(a, a->down_x, a->down_y);
        } else if (a->zoom > 1 && !view_in_region(a)) {
            render_region(a);
            compose(a);
        }
        a->scrolling = 0;
    }
}

/* ===================================================================== */
/*  Charging while powered off                                          */
/* ===================================================================== */
//
// When the charger is plugged into the powered-off tablet, the bootloader starts
// the same kernel in power-off charging mode (MTK boot_mode 8 or 9). Then only a
// battery display is shown:
//   - screen turns off after CHG_SCREEN_MS, short power press = on again
//   - hold power = boot normally (reboot)
//   - unplug = power off

#define CHG_SCREEN_MS 15000
#define CHG_HOLD_MS   2000

static int charger_boot(void)
{
    if (getenv("PIXI_CHARGER"))
        return 1;
    int mode = read_int_file("/sys/class/BOOT/BOOT/boot/boot_mode", 0);
    if (mode == 8 || mode == 9)
        return 1;
    char cmd[1024];
    read_str_file("/proc/cmdline", cmd, sizeof cmd);
    return strstr(cmd, "androidboot.mode=charger") != NULL;
}

static void draw_charger(struct app *a, const char *note)
{
    ui_rect(a, 0, 0, a->LW, a->LH, a->c_black);
    int cap = read_int_file(BAT_CAP, -1);
    char status[32], buf[64];
    read_str_file(BAT_STATUS, status, sizeof status);

    // Battery icon
    int bw = 260, bh = 460, bx = (a->LW - bw) / 2, by = a->LH / 2 - bh / 2 - 80;
    uint32_t frame = fb_color(a->fb, 0xC0, 0xC0, 0xC0);
    ui_rect(a, bx + bw / 2 - 50, by - 36, 100, 36, frame);
    ui_rect(a, bx, by, bw, bh, frame);
    ui_rect(a, bx + 14, by + 14, bw - 28, bh - 28, a->c_black);
    if (cap >= 0) {
        int full = bh - 44, h = full * (cap > 100 ? 100 : cap) / 100;
        uint32_t c = cap <= 15 ? fb_color(a->fb, 0xE0, 0x40, 0x30) : fb_color(a->fb, 0x40, 0xC0, 0x60);
        ui_rect(a, bx + 22, by + 22 + full - h, bw - 44, h, c);
        snprintf(buf, sizeof buf, "%d %%", cap);
    } else {
        snprintf(buf, sizeof buf, "?");
    }
    draw_centered(a, by + bh + 110, 72, 0xFFFFFF, buf);
    (void)note;
    fb_show(a->fb);
}

// Open input devices with a power key
static int open_power_keys(int *fds, int max)
{
    int n = 0;
    for (int i = 0; i < MAX_INPUTS && n < max; i++) {
        char path[32];
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0)
            continue;
        unsigned long bits[KEY_MAX / (8 * sizeof(long)) + 1];
        memset(bits, 0, sizeof bits);
        if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof bits), bits) >= 0 &&
            (((bits[KEY_POWER / (8 * sizeof(long))] >> (KEY_POWER % (8 * sizeof(long)))) & 1) ||
             ((bits[KEY_VOLUMEUP / (8 * sizeof(long))] >> (KEY_VOLUMEUP % (8 * sizeof(long)))) & 1)))
            fds[n++] = fd;
        else
            close(fd);
    }
    return n;
}

static void charger_mode(struct app *a)
{
    log_msg("<6>pixi: Lade-Modus (ausgeschaltet geladen)\n");
    set_rotation(a, 0);
    int bright = a->brightness;
    draw_charger(a, NULL);
    if (getenv("PIXI_FAKEFB"))
        return;

    int fds[MAX_INPUTS];
    int nk = open_power_keys(fds, MAX_INPUTS);
    struct pollfd pfd[MAX_INPUTS];
    for (int i = 0; i < nk; i++) {
        pfd[i].fd = fds[i];
        pfd[i].events = POLLIN;
    }

    long on_since = now_ms(), pressed_at = 0, last_draw = now_ms(), unplugged_at = 0;
    int screen_on = 1;
    for (;;) {
        poll(pfd, nk, 200);
        long t = now_ms();
        for (int i = 0; i < nk; i++) {
            struct input_event ev;
            while (read(fds[i], &ev, sizeof ev) == sizeof ev) {
                if (ev.type != EV_KEY || ev.code != KEY_POWER)
                    continue;
                if (ev.value == 1) {
                    pressed_at = t;
                } else if (ev.value == 0) {
                    pressed_at = 0;
                    if (!screen_on) {
                        set_brightness(a, bright);
                        screen_on = 1;
                    }
                    draw_charger(a, NULL);
                    on_since = last_draw = t;
                }
            }
        }
        if (pressed_at && t - pressed_at >= CHG_HOLD_MS) {
            // Long press: boot normally
            set_brightness(a, bright);
            draw_charger(a, tr(S_CHG_STARTING));
            log_msg("<6>pixi: Power lang gedrückt -> Neustart\n");
            sync();
            umount("/data");
            reboot(RB_AUTOBOOT);
        }
        if (screen_on && t - on_since > CHG_SCREEN_MS) {
            ui_rect(a, 0, 0, a->LW, a->LH, a->c_black);
            fb_show(a->fb);
            write_sysfs(BACKLIGHT, "0");
            a->brightness = bright;
            screen_on = 0;
        }
        if (screen_on && t - last_draw > 5000) {
            draw_charger(a, NULL);
            last_draw = t;
        }
        // Unplugged: power off (the kernel usually does this itself; this is the fallback)
        char status[32];
        read_str_file(BAT_STATUS, status, sizeof status);
        if (strcmp(status, "Discharging") == 0) {
            if (!unplugged_at)
                unplugged_at = t;
            else if (t - unplugged_at > 3000) {
                sync();
                umount("/data");
                reboot(RB_POWER_OFF);
            }
        } else {
            unplugged_at = 0;
        }
    }
}

/* ===================================================================== */
/*  Multitouch test: log raw touch events                               */
/* ===================================================================== */

static FILE *touchlog;
static int touchlog_count;

static const char *ev_name(int type, int code)
{
    static char buf[32];
    if (type == EV_SYN) {
        if (code == SYN_REPORT)    return "SYN_REPORT";
        if (code == SYN_MT_REPORT) return "SYN_MT_REPORT";
    } else if (type == EV_KEY) {
        if (code == BTN_TOUCH)     return "BTN_TOUCH";
    } else if (type == EV_ABS) {
        switch (code) {
        case ABS_X:              return "ABS_X";
        case ABS_Y:              return "ABS_Y";
        case ABS_PRESSURE:       return "ABS_PRESSURE";
        case ABS_MT_SLOT:        return "ABS_MT_SLOT";
        case ABS_MT_TOUCH_MAJOR: return "ABS_MT_TOUCH_MAJOR";
        case ABS_MT_WIDTH_MAJOR: return "ABS_MT_WIDTH_MAJOR";
        case ABS_MT_POSITION_X:  return "ABS_MT_POSITION_X";
        case ABS_MT_POSITION_Y:  return "ABS_MT_POSITION_Y";
        case ABS_MT_TRACKING_ID: return "ABS_MT_TRACKING_ID";
        case ABS_MT_PRESSURE:    return "ABS_MT_PRESSURE";
        }
    }
    snprintf(buf, sizeof buf, "type%d/code%d", type, code);
    return buf;
}

// Log file header: which axes does the touch driver report?
static void touchlog_start(struct touch *ts, int nt)
{
    touchlog = fopen(TOUCHLOG_FILE, "w");
    if (!touchlog)
        return;
    for (int i = 0; i < nt; i++) {
        char name[64] = "?";
        ioctl(ts[i].fd, EVIOCGNAME(sizeof name), name);
        fprintf(touchlog, "# Gerät %d: %s\n", i, name);
        unsigned long absbits[(ABS_MAX + 8 * sizeof(long)) / (8 * sizeof(long))] = { 0 };
        ioctl(ts[i].fd, EVIOCGBIT(EV_ABS, sizeof absbits), absbits);
        int codes[] = { ABS_X, ABS_Y, ABS_MT_SLOT, ABS_MT_TOUCH_MAJOR, ABS_MT_POSITION_X,
                        ABS_MT_POSITION_Y, ABS_MT_TRACKING_ID, ABS_MT_PRESSURE };
        for (unsigned k = 0; k < sizeof codes / sizeof codes[0]; k++) {
            int c = codes[k];
            if (!(absbits[c / (8 * sizeof(long))] & (1UL << (c % (8 * sizeof(long))))))
                continue;
            struct input_absinfo ai;
            memset(&ai, 0, sizeof ai);
            ioctl(ts[i].fd, EVIOCGABS(c), &ai);
            fprintf(touchlog, "#   %-20s min %d max %d\n", ev_name(EV_ABS, c), ai.minimum, ai.maximum);
        }
    }
    fprintf(touchlog, "# Zeit(ms)  Ereignis  Wert\n");
    fflush(touchlog);
}

static void touchlog_event(const struct input_event *ev)
{
    if (!touchlog)
        return;
    long ms = ev->input_event_sec * 1000L + ev->input_event_usec / 1000;
    fprintf(touchlog, "%ld %s %d\n", ms, ev_name(ev->type, ev->code), ev->value);
    if (++touchlog_count >= TOUCHLOG_MAX) {
        fprintf(touchlog, "# Ende (%d Ereignisse)\n", touchlog_count);
        fclose(touchlog);
        touchlog = NULL;
        sync();
    }
}

/* ===================================================================== */
/*  Diagnostics                                                         */
/* ===================================================================== */

static void list_dir(int out, const char *title, const char *path)
{
    dprintf(out, "\n===== %s (%s) =====\n", title, path);
    DIR *d = opendir(path);
    if (!d) {
        dprintf(out, "(nicht vorhanden)\n");
        return;
    }
    struct dirent *de;
    while ((de = readdir(d)))
        if (de->d_name[0] != '.')
            dprintf(out, "%s\n", de->d_name);
    closedir(d);
}

static void copy_file(int out, const char *title, const char *path)
{
    char buf[4096];
    dprintf(out, "\n===== %s (%s) =====\n", title, path);
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return;
    ssize_t n;
    while ((n = read(fd, buf, sizeof buf)) > 0)
        if (write(out, buf, n) < 0)
            break;
    close(fd);
}

static void write_diag(void)
{
    if (!mount_block(7, "/cache"))
        return;
    int out = open("/cache/pixi-diag.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out >= 0) {
        int len = klogctl(10, NULL, 0);
        char *kbuf = len > 0 ? malloc(len) : NULL;
        if (kbuf) {
            int n = klogctl(3, kbuf, len);
            dprintf(out, "===== dmesg =====\n");
            if (n > 0 && write(out, kbuf, n) < 0) { /* ignore */ }
            free(kbuf);
        }
        copy_file(out, "Interrupts", "/proc/interrupts");
        copy_file(out, "Mounts", "/proc/mounts");
        copy_file(out, "Akku", BAT_CAP);
        copy_file(out, "Boot-Modus", "/sys/class/BOOT/BOOT/boot/boot_mode");
        list_dir(out, "USB-Gadget", "/sys/class/android_usb/android0");
        list_dir(out, "USB mass_storage", "/sys/class/android_usb/android0/f_mass_storage");
        copy_file(out, "USB-Funktionen", "/sys/class/android_usb/android0/functions");
        copy_file(out, "Kernel-Kommandozeile", "/proc/cmdline");
        fsync(out);
        close(out);
    }
    umount("/cache");
}

/* ===================================================================== */
/*  Main program                                                        */
/* ===================================================================== */

static void hang(void)
{
    for (;;)
        pause();
}

int main(void)
{
    is_pid1 = (getpid() == 1);
    if (getenv("PIXI_BOOKS"))
        lib_root = getenv("PIXI_BOOKS");

    if (is_pid1) {
        setup_fs();
        mount_block(8, "/data");
    } else {
        kmsg = open("/dev/kmsg", O_WRONLY);
    }
    write_sysfs("/sys/class/misc/tp_cfg/cfg_load_enable", "1");

    struct fb fb;
    if (fb_open(&fb) != 0) {
        log_msg("<3>pixi: kein Framebuffer\n");
        if (is_pid1)
            hang();
        return 1;
    }

    struct app a;
    memset(&a, 0, sizeof a);
    a.fb = &fb;
    a.W = fb.var.xres;
    a.H = fb.var.yres;
    set_rotation(&a, read_int_file(ROT_FILE, 0) == 1);
    if (getenv("PIXI_ROT"))
        set_rotation(&a, atoi(getenv("PIXI_ROT")) == 1);
    a.c_white  = fb_color(&fb, 0xFF, 0xFF, 0xFF);
    a.c_black  = fb_color(&fb, 0x00, 0x00, 0x00);
    a.c_grey   = fb_color(&fb, 0x70, 0x70, 0x70);
    a.c_light  = fb_color(&fb, 0xE0, 0xE0, 0xE0);
    a.c_panel  = fb_color(&fb, 0x28, 0x2C, 0x34);
    a.c_button = fb_color(&fb, 0x3C, 0x44, 0x52);
    a.c_blue   = fb_color(&fb, 0x30, 0x80, 0xE0);
    a.c_orange = fb_color(&fb, 0xF0, 0x90, 0x20);

    set_brightness(&a, read_int_file(BRIGHT_FILE, 200));
    a.em10 = read_int_file(FONT_FILE, EM_DEFAULT);
    if (a.em10 < EM_MIN || a.em10 > EM_MAX)
        a.em10 = EM_DEFAULT;
    int l = read_int_file(LANG_FILE, DE);
    cur_lang = (l >= 0 && l < LANG_COUNT) ? l : DE;
    if (getenv("PIXI_LANG"))
        cur_lang = atoi(getenv("PIXI_LANG")) == 1 ? EN : DE;

    // Set up MuPDF
    a.ctx = fz_new_context(NULL, NULL, 64 << 20);
    fz_register_document_handlers(a.ctx);
    // EPUB/TXT: some margin, justified text, wrap long lines and overlong words
    fz_set_user_css(a.ctx, "@page { margin: 1.4em 1.5em } body { text-align: justify; overflow-wrap: break-word } "
                           "pre { white-space: pre-wrap; text-align: left; font-family: serif }");
    a.font = fz_new_base14_font(a.ctx, "Helvetica");
    a.screen = fz_new_pixmap_with_data(a.ctx, fz_device_bgr(a.ctx), a.W, a.H, NULL, 1,
                                       fb.fix.line_length, fb.mem);
    a.pagebuf = malloc((size_t)a.W * a.H * 4);
    a.zoom = 1;
    a.sxt = malloc(sizeof(int) * (a.W > a.H ? a.W : a.H));
    a.syt = malloc(sizeof(int) * (a.W > a.H ? a.W : a.H));
    a.ct = malloc(sizeof(int) * (a.W > a.H ? a.W : a.H));

    // Charger plugged into the powered-off tablet -> battery display only
    if (charger_boot()) {
        charger_mode(&a);
        goto dump;
    }

    // No splash screen of its own: the boot logo stays in the framebuffer
    // until the library is drawn for the first time.

    // Prepare the library (first run: move PDFs from /data to /data/books)
    if (is_pid1)
        migrate_books();
    mkdir(lib_root, 0775);
    mkdir(THUMB_DIR, 0775);
    if (is_pid1)
        sysfs_write(USB_DIR "/enable", "0");
    if (getenv("PIXI_SD")) {
        sd_root = getenv("PIXI_SD");
        sd_fake = 1;
    } else if (is_pid1) {
        sd_mount();
    }
    a.lib_dir[0] = 0;
    a.lib_hl = -1;
    a.view = V_LIB;
    audio_init();
    video_init(&a);
    lib_load(&a);
    if (getenv("PIXI_DIR"))
        snprintf(a.lib_dir, sizeof a.lib_dir, "%s", getenv("PIXI_DIR")), lib_load(&a);
    for (int i = 0; i < a.nent && i < 8; i++)
        if (a.ent[i].kind == E_PDF || a.ent[i].kind == E_CONTINUE)
            thumb_make(&a, &a.ent[i]);

    if (getenv("PIXI_OPEN")) {
        open_entry(&a, getenv("PIXI_OPEN"));
        a.menu = getenv("PIXI_MENU") != NULL;
        if (getenv("PIXI_NUMPAD")) {
            a.numpad = 1;
            snprintf(a.np_buf, sizeof a.np_buf, "%s", getenv("PIXI_NUMPAD"));
            a.np_cur = strlen(a.np_buf);
        }
    }
    a.about = getenv("PIXI_ABOUT") != NULL;
    a.qs = getenv("PIXI_QS") != NULL;
    compose(&a);
    if (getenv("PIXI_FAKEFB") && getenv("PIXI_SHOT"))
        screenshot(&a);
    int ok = 1;
    long sd_checked = now_ms(), last_ev_ms = 0;

dump:
    // PC test mode: save the image and exit
    if (getenv("PIXI_FAKEFB")) {
        FILE *f = fopen(getenv("PIXI_FAKEFB"), "wb");
        if (f) {
            fwrite(fb.mem, 1, fb.size, f);
            fclose(f);
        }
        return 0;
    }

    struct touch ts[MAX_INPUTS];
    int nt = touch_open_all(ts);
    int pk[4];
    int nk = is_pid1 ? open_power_keys(pk, 4) : 0;
    struct pollfd pfd[MAX_INPUTS + 4];
    for (int i = 0; i < nt; i++) {
        pfd[i].fd = ts[i].fd;
        pfd[i].events = POLLIN;
    }
    for (int i = 0; i < nk; i++) {
        pfd[nt + i].fd = pk[i];
        pfd[nt + i].events = POLLIN;
    }
    int np = nt + nk;
    pfd[np].fd = vid.pipe_r;
    pfd[np].events = POLLIN;
    long pk_down = 0;
    int pk_long = 0;

    if (is_pid1)
        touchlog_start(ts, nt);

    int finger = 0;
    int ticks = 0;
    int last_x = 0, last_y = 0;
    int wait_all_up = 0;
    int pinched = 0;

    for (;;) {
        // Short timeout while a finger is down: missing events count as "released"
        // in case the driver reports no BTN_TOUCH.
        if (!finger && now_ms() - sd_checked > (usb_active ? 1000 : 2000)) {
            sd_poll(&a);
            usb_poll(&a);
            sd_checked = now_ms();
        }
        int need_thumb = !finger ? lib_missing_thumb(&a) : -1;
        // Views where a resting finger stays down (the driver reports the release):
        // library, editor, player, numpad - they support hold/repeat
        int lib_finger = finger && (a.view == V_LIB || a.view == V_PLAYER || a.view == V_VIDEO || a.view == V_REC ||
                                    a.sheet == SH_EDIT || a.numpad);
        struct au_status astat;
        audio_status(&astat);
        // Refresh the player/mini bar every half second while music is playing
        int au_live = audio_active(&astat) && astat.state == A_PLAY && !a.screen_off && !a.about &&
                      (a.view == V_PLAYER || (a.view == V_LIB && !a.sheet));
        int rc = poll(pfd, np + (vid.pipe_r >= 0), a.view == V_REC ? 100 : a.view == V_VIDEO && a.vo_on ? 200 : a.rep_at || a.vol_held ? 30 : pk_down || lib_finger ? 100 : finger ? (a.pinching ? PINCH_REST_MS : 150) :
                               a.tap_waiting ? 60 : need_thumb >= 0 ? 0 : a.vol_until || a.shot_until ? 200 : au_live ? 500 : 1000);
        if (rc > 0 && vid.pipe_r >= 0 && (pfd[np].revents & POLLIN)) {
            char b[64];
            while (read(vid.pipe_r, b, sizeof b) > 0) {}
            if (a.view == V_VIDEO && !a.screen_off && !a.sheet)
                compose(&a);
            if (--rc == 0) {
                video_tick(&a);
                continue;
            }
        }
        audio_tick(&a);
        video_tick(&a);
        if (a.view == V_REC && !a.screen_off && !finger)
            compose(&a);
        if (a.rep_at && finger && now_ms() >= a.rep_at) {
            long t = now_ms();
            if (a.rep_kind == 1)
                kb_press(&a, a.rep_x, a.rep_y);
            else if (a.rep_kind == 2 && a.numpad)
                numpad_key(&a, a.rep_np);
            a.rep_at = a.rep_at ? t + KREP_EVERY : 0;
        } else if (a.rep_at && !finger) {
            a.rep_at = 0;
        }
        if (a.vol_held && now_ms() >= a.vol_rep_at) {
            volume_key(&a, a.vol_held > 0);
            // Delayed first step of volume up: repeat starts at the usual time
            a.vol_rep_at = now_ms() + (a.vol_pending ? KREP_DELAY - SHOT_WAIT_MS : 120);
            a.vol_pending = 0;
            if (!a.screen_off)
                compose(&a);
        }
        if (a.vol_until && now_ms() > a.vol_until) {
            a.vol_until = 0;
            if (!a.screen_off)
                compose(&a);
        }
        if (a.shot_until && now_ms() > a.shot_until) {
            a.shot_until = 0;
            if (!a.screen_off)
                compose(&a);
        }

        // Power key: short = screen off/on, long = "Power off?" dialog, + volume up = screenshot
        int key_event = 0;
        for (int i = 0; i < nk; i++) {
            if (rc <= 0 || !(pfd[nt + i].revents & POLLIN))
                continue;
            struct input_event ev;
            while (read(pk[i], &ev, sizeof ev) == sizeof ev) {
                if (ev.type == EV_KEY && (ev.code == KEY_VOLUMEUP || ev.code == KEY_VOLUMEDOWN)) {
                    if (ev.value == 1 && ev.code == KEY_VOLUMEUP && pk_down && !a.screen_off) {
                        // Power is already held: screenshot instead of louder
                        pk_long = 1;
                        screenshot(&a);
                    } else if (ev.value == 1 && ev.code == KEY_VOLUMEUP) {
                        // Wait in case power follows (screenshot, volume stays)
                        struct au_status vs;
                        audio_status(&vs);
                        a.vol_before = vs.volume;
                        a.vol_held = 1;
                        a.vol_pending = 1;
                        a.vol_rep_at = now_ms() + SHOT_WAIT_MS;
                    } else if (ev.value == 1) {
                        volume_key(&a, 0);
                        a.vol_held = -1;
                        a.vol_pending = 0;
                        a.vol_rep_at = now_ms() + KREP_DELAY;
                        if (!a.screen_off)
                            compose(&a);
                    } else if (ev.value == 0) {
                        if (a.vol_pending && ev.code == KEY_VOLUMEUP) {
                            // Released before the wait was over: one step
                            volume_key(&a, 1);
                            if (!a.screen_off)
                                compose(&a);
                        }
                        a.vol_pending = 0;
                        a.vol_held = 0;
                        struct au_status as;
                        audio_status(&as);
                        write_int_file(VOL_FILE, as.volume);
                    }
                    key_event = 1;
                    continue;
                }
                if (ev.type != EV_KEY || ev.code != KEY_POWER)
                    continue;
                key_event = 1;
                if (ev.value == 1) {
                    pk_down = now_ms();
                    pk_long = 0;
                    if (a.vol_held > 0 && !a.screen_off) {
                        // Volume up already held: drop or undo its step, then screenshot.
                        // pk_long = 1 keeps the release from switching the screen off.
                        a.vol_held = 0;
                        a.vol_pending = 0;
                        audio_set_volume(a.vol_before);
                        pk_long = 1;
                        screenshot(&a);
                    }
                } else if (ev.value == 0 && pk_down) {
                    if (!pk_long) {
                        if (a.pw_ask) {
                            a.pw_ask = 0;
                            compose(&a);
                        } else {
                            screen_set(&a, a.screen_off);
                            finger = 0;
                            a.tap_pending = a.scrolling = 0;
                            a.drag = DRAG_NONE;
                            a.tap_waiting = 0;
                        }
                    }
                    pk_down = 0;
                }
            }
        }
        if (pk_down && !pk_long && now_ms() - pk_down >= PWR_LONG_MS) {
            pk_long = 1;
            if (a.screen_off)
                screen_set(&a, 1);
            a.pw_ask = 1;
            compose(&a);
        }
        if (key_event && rc > 0) {
            int touch_ready = 0;
            for (int i = 0; i < nt; i++)
                touch_ready |= pfd[i].revents & POLLIN;
            if (!touch_ready)
                continue;
        }
        if (ok)
            tap_timeout(&a);
        if (rc == 0) {
            if (lib_finger && !a.pinching) {
                // Library: a resting finger is not a release (the driver reports that itself),
                // otherwise there would be no long press.
                lib_hold_check(&a);
                ed_hold_check(&a);
                if (now_ms() - last_ev_ms > (a.rep_at ? 30000 : 4000)) {
                    finger = 0;
                    on_up(&a);
                }
                continue;
            }
            if (finger) {
                finger = 0;
                if (a.pinching) {
                    // Fingers resting (touch reports nothing): render sharp already. If they move on,
                    // the gesture continues; a single finger afterwards is ignored until all are up.
                    pinch_end(&a);
                    compose(&a);
                    wait_all_up = 1;
                } else {
                    wait_all_up = 0;
                    on_up(&a);
                }
            } else if (need_thumb >= 0) {
                thumb_make(&a, &a.ent[need_thumb]);
                compose(&a);
            } else if (a.tap_waiting) {
            } else {
                ticks++;
                if (au_live && !finger)
                    compose(&a);
                if (ticks == 10 && is_pid1)
                    write_diag();
                if (ok && (a.menu || a.view == V_LIB) && ticks % 30 == 0)
                    compose(&a);
            }
            continue;
        }
        if (rc < 0 || !ok)
            continue;

        int moved = 0;
        for (int i = 0; i < nt; i++) {
            if (!(pfd[i].revents & POLLIN))
                continue;
            struct touch *t = &ts[i];
            struct input_event ev;
            while (read(t->fd, &ev, sizeof ev) == sizeof ev) {
                touchlog_event(&ev);
                last_ev_ms = now_ms();
                if (ev.type == EV_ABS) {
                    if (ev.code == ABS_MT_POSITION_X)      { t->cx = ev.value; t->hcx = 1; t->mt = 1; }
                    else if (ev.code == ABS_MT_POSITION_Y) { t->cy = ev.value; t->hcy = 1; t->mt = 1; }
                    else if (ev.code == ABS_X)             { t->x = ev.value; t->have_x = 1; }
                    else if (ev.code == ABS_Y)             { t->y = ev.value; t->have_y = 1; }
                } else if (ev.type == EV_SYN && ev.code == SYN_MT_REPORT) {
                    // Protocol A: one finger fully described
                    if (t->hcx && t->hcy && t->n < MAX_CONTACTS) {
                        t->px[t->n] = t->cx;
                        t->py[t->n] = t->cy;
                        t->n++;
                    }
                    t->hcx = t->hcy = 0;
                } else if (ev.type == EV_KEY && ev.code == BTN_TOUCH && ev.value == 0) {
                    t->n = 0;
                    t->have_x = t->have_y = 0;
                } else if (ev.type == EV_SYN && ev.code == SYN_REPORT && a.screen_off) {
                    t->n = 0;
                    t->have_x = t->have_y = 0;
                } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                    // End of a frame: all fingers of this moment are known
                    int n = t->n;
                    int rx[MAX_CONTACTS], ry[MAX_CONTACTS];
                    if (t->mt) {
                        for (int k = 0; k < n; k++) { rx[k] = t->px[k]; ry[k] = t->py[k]; }
                    } else if (t->have_x && t->have_y) {
                        n = 1;
                        rx[0] = t->x;
                        ry[0] = t->y;
                    }
                    t->n = 0;
                    t->have_x = t->have_y = 0;

                    float lx[MAX_CONTACTS], ly[MAX_CONTACTS];
                    for (int k = 0; k < n; k++) {
                        int sx, sy;
                        touch_to_logical(&a, scale_abs(rx[k], &t->ax, a.W), scale_abs(ry[k], &t->ay, a.H), &sx, &sy);
                        lx[k] = sx;
                        ly[k] = sy;
                    }

                    // Pinch zoom only in the reader
                    int overlay = a.menu || a.numpad || a.about || a.pw_ask || a.sheet || a.view != V_READER;
                    if (n == 0) {
                        if (a.pinching)
                            pinch_end(&a), compose(&a);
                        else if (finger)
                            on_up(&a);
                        finger = 0;
                        wait_all_up = 0;
                    } else if (n >= 2 && !overlay && a.drag == DRAG_NONE) {
                        if (!a.pinching)
                            pinch_start(&a, lx[0], ly[0], lx[1], ly[1]);
                        else if (pinch_update(&a, lx[0], ly[0], lx[1], ly[1]))
                            pinched = 1;
                        finger = 1;
                    } else if (a.pinching) {
                        // One finger lifted: apply the zoom, ignore the rest until all are up
                        pinch_end(&a);
                        compose(&a);
                        wait_all_up = 1;
                    } else if (!wait_all_up) {
                        int sx = (int)lx[0], sy = (int)ly[0];
                        if (!finger) {
                            finger = 1;
                            on_down(&a, sx, sy);
                        } else if (sx != last_x || sy != last_y) {
                            moved |= on_move(&a, sx, sy);
                        }
                        last_x = sx;
                        last_y = sy;
                    }
                }
            }
        }
        if (pinched) {
            pinch_preview(&a);
            pinched = 0;
        }
        if (moved)
            compose(&a);
        if (finger && a.view == V_LIB)
            lib_hold_check(&a);
        if (finger && a.sheet == SH_EDIT)
            ed_hold_check(&a);
    }
}
