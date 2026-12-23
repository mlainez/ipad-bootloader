/* SPDX-License-Identifier: GPL-2.0-only */
/* ipad-boot: iOS as a headless boot loader for Linux.
 *
 *   daemon   run by launchd at boot (local.ipad-bootloader): unless the
 *            configuration disables it, a one-shot request, the failure
 *            count or the stop file during the escape window keep iOS up in
 *            bootloader mode; otherwise the helper's "boot" starts Linux
 *   console  run by launchd, kept alive (local.ipad-bootloader.console): a
 *            root login shell on the dock UART
 *   status   configuration, state, mode and the end of the log
 *   systems  the Linux systems the helper finds on the flash
 *   stop     keep iOS up: ends the daemon's escape window in bootloader mode
 *   shell    the same, and ends fastboot mode: SSH is on again
 *   boot [SYSTEM]        reset the failure count and start Linux now (SYSTEM: its partition's
 *                        number or name, or its title in the menu; none: the countdown's choice)
 *   ram FILE start the payload FILE from RAM, once; no partition is read or changed
 *   partitions           every partition: number, name, bytes
 *   dump PARTITION [OFFSET BYTES]   its contents to standard output
 *   reboot [bootloader|poweroff]    restart, once into fastboot mode, or power off
 *   flash PARTITION      the image on standard input, raw or sparse, into a Linux partition
 *   erase PARTITION      zeros over a Linux partition
 *   fastboot run by launchd, kept alive (local.ipad-bootloader.fastboot): a fastboot device on
 *            the USB cable; each of its commands runs the command here of the same purpose
 *   reset    reset the failure count and forget the used request token
 *   enable   headless iOS and automatic start from the next restart
 *   disable  the normal home screen from the next restart
 *
 * When the helper lists the systems on the flash (its "systems" command), the daemon
 * shows "Nothing to boot" when none can start, counts down to the one there is, or shows
 * a menu of them, tap to start one, counting down to the one started last.
 *
 * The decisions are in bootlogic.c. Log lines go out with write(), whole,
 * so that none is lost or split at an exec, and to iOS's system log. Nothing here divides: the A4
 * has no divide instruction and no helper is linked. */
#include "bootlogic.h"
#include "device.h"
#include "fastboot.h"
#include "ioreg_text.h"
#include "screen.h"
#include "usb_function.h"

typedef long time_t;
struct tm {
    int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst;
    long tm_gmtoff;
    char *tm_zone;
};
/* Darwin's termios: tcflag_t and speed_t are unsigned long, NCCS is 20. */
struct termios {
    unsigned long c_iflag, c_oflag, c_cflag, c_lflag;
    unsigned char c_cc[20];
    unsigned long c_ispeed, c_ospeed;
};
_Static_assert(sizeof(struct termios) == 44, "Darwin's 32-bit struct termios");
typedef __builtin_va_list va_list;

extern long read(int, void *, size_t), write(int, const void *, size_t);
extern int open(const char *, int, ...), close(int), fsync(int), unlink(const char *);
extern int rename(const char *, const char *), mkdir(const char *, unsigned short), chdir(const char *);
extern long long lseek(int, long long, int);
extern int fork(void), waitpid(int, int *, int), pipe(int[2]), dup2(int, int), setsid(void);
extern int execve(const char *, char *const[], char *const[]);
extern int ioctl(int, unsigned long, ...), fcntl(int, int, ...);
extern unsigned sleep(unsigned);
extern void sync(void), _exit(int);
extern time_t time(time_t *);
extern struct tm *gmtime_r(const time_t *, struct tm *);
extern int snprintf(char *, size_t, const char *, ...), vsnprintf(char *, size_t, const char *, va_list);
extern int strcmp(const char *, const char *);
extern void *memcpy(void *, const void *, size_t);
extern int *__error(void);
extern int socket(int, int, int), bind(int, const void *, unsigned), listen(int, int);
extern int accept(int, void *, unsigned *), setsockopt(int, int, int, const void *, unsigned);
extern int poll(void *, unsigned, int);
extern int gettimeofday(void *, void *);
extern int sysctlbyname(const char *, void *, size_t *, void *, size_t);
extern void *malloc(size_t), *dlopen(const char *, int), *dlsym(void *, const char *);
extern void (*signal(int, void (*)(int)))(int);
extern void openlog(const char *, int, int), syslog(int, const char *, ...);

/* IOMobileFramebuffer, IOSurface (private frameworks), IOKit's HID event system and
 * CoreFoundation's run loop, as iOS 5 exports them */
extern int IOMobileFramebufferGetMainDisplay(void **fb);
extern int IOMobileFramebufferGetLayerDefaultSurface(void *fb, int layer, void **surface);
extern int IOSurfaceLock(void *s, unsigned options, unsigned *seed);
extern int IOSurfaceUnlock(void *s, unsigned options, unsigned *seed);
extern void *IOSurfaceGetBaseAddress(void *s);
extern unsigned long IOSurfaceGetBytesPerRow(void *s), IOSurfaceGetWidth(void *s), IOSurfaceGetHeight(void *s);
extern unsigned IOSurfaceGetPixelFormat(void *s);
extern void *IOHIDEventSystemCreate(void *allocator);
extern unsigned char IOHIDEventSystemOpen(void *sys, void (*cb)(void *, void *, void *, void *), void *target,
                                          void *refcon, void *unused);
extern unsigned char IOHIDEventSystemSetProperty(void *sys, const void *key, const void *value);
extern const void *CFNumberCreate(const void *allocator, long type, const void *value);
extern unsigned IOHIDEventGetType(void *event);
extern long IOHIDEventGetIntegerValue(void *event, unsigned field);
extern float IOHIDEventGetFloatValue(void *event, unsigned field);
extern const void *IOHIDEventGetChildren(void *event);
extern long CFArrayGetCount(const void *array);
extern const void *CFArrayGetValueAtIndex(const void *array, long index);
extern int CFRunLoopRunInMode(const void *mode, double seconds, unsigned char return_after_source);
extern const void *kCFRunLoopDefaultMode;

#define O_RDONLY 0x0000
#define O_WRONLY 0x0001
#define O_RDWR 0x0002
#define O_NONBLOCK 0x0004
#define O_APPEND 0x0008
#define O_CREAT 0x0200
#define O_TRUNC 0x0400
#define O_NOCTTY 0x20000
#define F_SETFL 4
#define EINTR 4
#define EEXIST 17
#define TIOCGETA 0x402c7413UL
#define TIOCSETA 0x802c7414UL
#define TIOCFLUSH 0x80047410UL
#define TIOCSCTTY 0x20007461UL

#define LOG "/var/log/ipad-bootloader.log"
#define CONF "/etc/ipad-bootloader.conf"
#define STATE_DIR "/var/db/ipad-bootloader"
#define STATE STATE_DIR "/state"
#define LAST_SYSTEM STATE_DIR "/system"
#define NEXT STATE_DIR "/next" /* a one-shot request made in iOS, a line as the helpers' */
#define STOP "/var/run/ipad-boot.stop"
#define NO_SSH "/var/run/ipad-boot.nossh" /* sshd's wrapper refuses connections while it is there */
#define STATUS "/var/run/ipad-boot.status"
#define LAUNCHCTL "/bin/launchctl"
#define FASTBOOT_PLIST "/Library/LaunchDaemons/local.ipad-bootloader.fastboot.plist"
#define FASTBOOT_STATUS "/var/run/ipad-boot.fastboot" /* what fastboot does now; empty: it waits */
#define FASTBOOT_TRIES "/var/run/ipad-boot.fastboot.tries"
#define VERSION_FILE "/usr/share/ipad-bootloader/VERSION"
#define CONSOLE_PLIST "/Library/LaunchDaemons/local.ipad-bootloader.console.plist"
#define LIST_MAX 64
#define TAIL_LINES 10
#define PATH_ENV "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"

static char text[TEXT_MAX], edited[TEXT_MAX];

static size_t length_of(const char *s)
{
    size_t n = 0;
    while (s[n])
        ++n;
    return n;
}

static void out(const char *s) { write(1, s, length_of(s)); }

/* One timestamped line in the log; also on standard output when echo. */
static void note_v(int echo, const char *format, va_list args)
{
    char line[512];
    struct tm tm;
    time_t now = time(0);
    int at = 0, n, fd;
    if (gmtime_r(&now, &tm))
        at = snprintf(line, sizeof(line), "%04d-%02d-%02dT%02d:%02d:%02dZ ", tm.tm_year + 1900, tm.tm_mon + 1,
                      tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    if (at < 0)
        at = 0;
    n = vsnprintf(line + at, sizeof(line) - 1 - (size_t)at, format, args);
    if (n < 0)
        n = 0;
    if ((size_t)at + (size_t)n > sizeof(line) - 2)
        n = (int)(sizeof(line) - 2 - (size_t)at);
    line[at + n] = 0;
    syslog(5, "%s", line + at); /* LOG_NOTICE */
    line[at + n] = '\n';
    fd = open(LOG, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) {
        write(fd, line, (size_t)(at + n + 1));
        close(fd);
    }
    if (echo)
        write(1, line + at, (size_t)n + 1);
}

static void note(const char *format, ...)
{
    va_list args;
    __builtin_va_start(args, format);
    note_v(0, format, args);
    __builtin_va_end(args);
}

/* Logged and printed: what a command run by hand does. */
static void say(const char *format, ...)
{
    va_list args;
    __builtin_va_start(args, format);
    note_v(1, format, args);
    __builtin_va_end(args);
}

static int exists(const char *path)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0)
        return 0;
    close(fd);
    return 1;
}

/* The file's text, NUL-terminated, into buffer; its length, or -1. */
static long read_text(const char *path, char *buffer, size_t size)
{
    int fd = open(path, O_RDONLY);
    size_t n = 0;
    long r;
    if (fd < 0)
        return -1;
    while (n < size - 1 && (r = read(fd, buffer + n, size - 1 - n)) > 0)
        n += (size_t)r;
    close(fd);
    buffer[n] = 0;
    return (long)n;
}

/* Replaces path with data through a synced temporary file. */
static int write_file(const char *path, const char *data, size_t n)
{
    char temporary[256];
    int fd, ok;
    snprintf(temporary, sizeof(temporary), "%s.new", path);
    fd = open(temporary, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return -1;
    ok = write(fd, data, n) == (long)n && fsync(fd) == 0;
    ok = close(fd) == 0 && ok && rename(temporary, path) == 0;
    if (!ok)
        unlink(temporary);
    sync();
    return ok ? 0 : -1;
}

/* milliseconds on the clock, without a division */
static unsigned long long now_ms(void)
{
    struct {
        long sec;
        int usec;
    } tv = {0, 0};
    gettimeofday(&tv, 0);
    /* usec / 1000 as usec * 1049 >> 20: at most one millisecond off below a second */
    return (unsigned long long)tv.sec * 1000u + (((unsigned)tv.usec * 1049u) >> 20);
}

/* A stage of the boot is over: logged with the milliseconds since iOS's kernel started, for
 * reading in the log. */
static void mark(const char *stage)
{
    struct {
        long sec;
        int usec;
    } boot = {0, 0};
    size_t n = sizeof(boot);
    if (sysctlbyname("kern.boottime", &boot, &n, 0, 0) || !boot.sec)
        return;
    note("boot +%u ms: %s",
         (unsigned)(now_ms() - (unsigned long long)boot.sec * 1000u - (((unsigned)boot.usec * 1049u) >> 20)), stage);
}

static void load_config(struct config *c)
{
    long n = read_text(CONF, text, sizeof(text));
    config_parse(c, text, n < 0 ? 0 : (size_t)n);
}

/* until "ipad-boot enable" stores one in CONF: the first helper there is */
static void find_helper(struct config *c)
{
    static const char *const helpers[] = HELPERS;
    for (size_t i = 0; !c->helper[0] && i < sizeof(helpers) / sizeof(helpers[0]); i++)
        if (exists(helpers[i]))
            snprintf(c->helper, sizeof(c->helper), "%s", helpers[i]);
}

static void load_state(struct state *s)
{
    long n = read_text(STATE, text, sizeof(text));
    state_parse(s, text, n < 0 ? 0 : (size_t)n);
}

static int save_state(const struct state *s)
{
    char buffer[256];
    size_t n = state_format(s, buffer, sizeof(buffer));
    if (mkdir(STATE_DIR, 0755) && *__error() != EEXIST)
        return -1;
    if (!n || write_file(STATE, buffer, n)) {
        note("cannot write %s", STATE);
        return -1;
    }
    return 0;
}

static void set_status(const char *mode, const char *reason)
{
    char buffer[256];
    int n = snprintf(buffer, sizeof(buffer), "mode=%s\nreason=%s\nsince=%ld\n", mode, reason, (long)time(0));
    if (n > 0 && (size_t)n < sizeof(buffer))
        write_file(STATUS, buffer, (size_t)n);
}

/* Runs args[0] with args and the PATH environment; its standard output goes
 * to capture when given (at most size - 1 bytes kept, NUL-terminated), else
 * to the log, as does its standard error. Its exit status, or -1. */
static int run(char *const args[], char *capture, size_t size)
{
    char *env[] = {PATH_ENV, 0};
    int log = open(LOG, O_WRONLY | O_CREAT | O_APPEND, 0644), fds[2] = {-1, -1}, child, status = 0, r;
    size_t n = 0;
    if (capture && pipe(fds)) {
        if (log >= 0)
            close(log);
        return -1;
    }
    child = fork();
    if (child == 0) {
        int null = open("/dev/null", O_RDONLY);
        if (null >= 0)
            dup2(null, 0);
        if (log >= 0) {
            dup2(log, 1);
            dup2(log, 2);
        }
        if (capture)
            dup2(fds[1], 1);
        execve(args[0], args, env);
        _exit(127);
    }
    if (capture) {
        char discard[256];
        close(fds[1]);
        while (child > 0) {
            long got = n < size - 1 ? read(fds[0], capture + n, size - 1 - n) : read(fds[0], discard, sizeof(discard));
            if (got > 0 && n < size - 1)
                n += (size_t)got;
            else if (got == 0 || (got < 0 && *__error() != EINTR))
                break;
        }
        capture[n] = 0;
        close(fds[0]);
    }
    if (log >= 0)
        close(log);
    if (child < 0)
        return -1;
    while ((r = waitpid(child, &status, 0)) < 0 && *__error() == EINTR)
        ;
    if (r != child || (status & 0x7f))
        return -1;
    return (status >> 8) & 0xff;
}

extern void *IOServiceMatching(const char *);
extern unsigned IOServiceGetMatchingService(unsigned, void *);
extern int IORegistryEntrySetCFProperty(unsigned, const void *, const void *);
extern int IOObjectRelease(unsigned);
extern const void *CFStringCreateWithCString(const void *, const char *, unsigned);
extern unsigned char CFStringGetCString(const void *, char *, long, unsigned);
extern void CFRelease(const void *);

/* The power manager refuses to sleep (kIOReturnNotPermitted) until the
 * system's boot is declared complete, which SpringBoard does at the end of a
 * normal boot; with SpringBoard disabled the bootloader declares it, or
 * k48ap-hold's sleep, and so the start of Linux, never happens. */
static void boot_complete(void)
{
    unsigned root = IOServiceGetMatchingService(0, IOServiceMatching("IOPMrootDomain"));
    const void *key = CFStringCreateWithCString(0, "System Boot Complete", 0x08000100U);
    const void *value = CFStringCreateWithCString(0, "yes", 0x08000100U);
    int r = root && key && value ? IORegistryEntrySetCFProperty(root, key, value) : -1;
    note("power manager: system boot complete (%d)", r);
    if (key)
        CFRelease(key);
    if (value)
        CFRelease(value);
    if (root)
        IOObjectRelease(root);
}

static const char *launcher_of(unsigned n);

/* the helper's boot, of system N (its partition) when N is not 0; a partition another
 * launcher owns (LAUNCHERS) starts through that launcher's own boot */
static int helper_boot(const char *helper, unsigned n)
{
    int status;
    char number[12];
    const char *own = n ? launcher_of(n) : 0;
    if (own)
        helper = own;
    char *args[] = {(char *)helper, "boot", n && !own ? number : 0, 0};
    snprintf(number, sizeof(number), "%u", n);
    boot_complete();
    note("starting Linux: %s boot %s", helper, n && !own ? number : "");
    status = run(args, 0, 0);
    note("%s boot: exit status %d", helper, status);
    if (!status && n) {
        int k = snprintf(number, sizeof(number), "%u\n", n);
        if (mkdir(STATE_DIR, 0755) == 0 || *__error() == EEXIST)
            write_file(LAST_SYSTEM, number, (size_t)k);
    }
    return status;
}

/* the system started last, 0 when none is recorded */
static unsigned last_system(void)
{
    char buffer[16];
    unsigned n = 0;
    if (read_text(LAST_SYSTEM, buffer, sizeof(buffer)) <= 0)
        return 0;
    for (const char *c = buffer; *c >= '0' && *c <= '9' && n < 1000; c++)
        n = n * 10 + (unsigned)(*c - '0');
    return n;
}

/* ---- the systems on the flash, as the helper lists them ---------------------------- */

#define SYSTEMS_MAX 12
struct system {
    unsigned n;           /* partition number */
    int ok;               /* it can start */
    const char *launcher; /* the LAUNCHERS program that starts it, or 0: the helper */
    char partition[40], label[20], detail[128];
    char title[64], subtitle[96], line[200];
};
static struct system systems[SYSTEMS_MAX];
static int systems_count;
static char listing[4096];

struct launcher {
    const char *partition, *program, *title;
};
static const struct launcher launchers[] = LAUNCHERS;

static const char *launcher_of(unsigned n)
{
    for (int i = 0; i < systems_count; i++)
        if (systems[i].n == n)
            return systems[i].launcher;
    return 0;
}

/* a partition the helper cannot start, but an installed launcher of LAUNCHERS owns */
static void claim(struct system *s, const char *helper)
{
    for (size_t i = 0; i < sizeof(launchers) / sizeof(launchers[0]); i++)
        if (!s->ok && !strcmp(s->partition, launchers[i].partition) && strcmp(helper, launchers[i].program) &&
            exists(launchers[i].program)) {
            s->ok = 1;
            s->launcher = launchers[i].program;
            snprintf(s->title, sizeof(s->title), "%s", launchers[i].title);
            snprintf(s->subtitle, sizeof(s->subtitle), "Partition %u (%s), its own launcher", s->n, s->partition);
            snprintf(s->line, sizeof(s->line), "%s (partition %u): through %s", s->partition, s->n, s->launcher);
        }
}

/* copies the tab- or line-ended field at *P into OUT, moving *P past it */
static void field(const char **p, char *out, size_t size)
{
    size_t n = 0;
    while (**p && **p != '\t' && **p != '\n') {
        if (n < size - 1)
            out[n++] = **p;
        (*p)++;
    }
    out[n] = 0;
    if (**p == '\t')
        (*p)++;
}

/* the helper's "systems": how many it lists, or -1 when it has no such command */
static int list_systems(const char *helper)
{
    char *args[] = {(char *)helper, "systems", 0};
    char status[16], number[8];
    int count = 0, code = run(args, listing, sizeof(listing));
    if (code == 64 || code < 0)
        return -1;
    for (const char *p = listing; *p && count < SYSTEMS_MAX;) {
        if (p[0] == 's' && p[1] == 'y' && p[2] == 's' && p[3] == 't' && p[4] == 'e' && p[5] == 'm' && p[6] == '\t') {
            struct system *s = &systems[count];
            p += 7;
            field(&p, number, sizeof(number));
            field(&p, status, sizeof(status));
            field(&p, s->partition, sizeof(s->partition));
            field(&p, s->label, sizeof(s->label));
            field(&p, s->detail, sizeof(s->detail));
            s->n = 0;
            for (const char *c = number; *c >= '0' && *c <= '9'; c++)
                s->n = s->n * 10 + (unsigned)(*c - '0');
            s->ok = !strcmp(status, "ok");
            s->launcher = 0;
            snprintf(s->title, sizeof(s->title), "%s", s->label[0] ? s->label : s->partition);
            snprintf(s->subtitle, sizeof(s->subtitle), "Partition %u (%s)", s->n, s->partition);
            snprintf(s->line, sizeof(s->line), "%s (partition %u): %s", s->partition, s->n, s->detail);
            claim(s, helper);
            if (s->n)
                count++;
        }
        while (*p && *p != '\n')
            p++;
        if (*p)
            p++;
    }
    systems_count = count;
    return count;
}

/* the partitions as RAM_HELPER lists them, into LIST; their number */
static unsigned list_partitions(struct fastboot_partition *list)
{
    static char lines[2048];
    char *args[] = {RAM_HELPER, "partitions", 0};
    unsigned n = 0;
    if (run(args, lines, sizeof(lines)))
        return 0;
    for (const char *p = lines; *p && n < FASTBOOT_PARTITIONS;) {
        struct fastboot_partition *q = &list[n];
        char word[24];
        field(&p, word, sizeof(word));
        if (!strcmp(word, "partition")) {
            field(&p, word, sizeof(word)); /* its number */
            field(&p, q->name, sizeof(q->name));
            field(&p, word, sizeof(word));
            q->bytes = 0;
            for (const char *c = word; *c >= '0' && *c <= '9'; c++)
                q->bytes = q->bytes * 10 + (unsigned)(*c - '0');
            field(&p, q->type, sizeof(q->type));
            field(&p, word, sizeof(word));
            q->writable = !strcmp(word, "linux");
            n++;
        }
        while (*p && *p != '\n')
            p++;
        if (*p)
            p++;
    }
    return n;
}

/* ---- the boot prompt: the display, the Home button, ipad-hold ---------------------- */

static void *surface;
/* the upright iPad's width and height in pixels (the surface is turned) */
static unsigned portrait_w = 768, portrait_h = 1024;
/* a frame, drawn here and then copied to the surface whole, so that nothing flickers */
static uint32_t frame[1024 * 768];

/* the display's default surface, if it is the BGRA one this draws into */
static int screen_open(void)
{
    void *fb = 0;
    if (IOMobileFramebufferGetMainDisplay(&fb) || !fb || IOMobileFramebufferGetLayerDefaultSurface(fb, 0, &surface) ||
        !surface || IOSurfaceGetPixelFormat(surface) != 0x42475241u ||   /* 'BGRA' */
        IOSurfaceGetWidth(surface) * IOSurfaceGetHeight(surface) > sizeof(frame) / 4) {
        surface = 0;
        note("daemon: no display surface to draw on");
        return -1;
    }
    portrait_w = (unsigned)IOSurfaceGetHeight(surface);
    portrait_h = (unsigned)IOSurfaceGetWidth(surface);
    return 0;
}

enum shown { SHOW_COUNTDOWN, SHOW_BOOTLOADER, SHOW_FASTBOOT, SHOW_STARTING, SHOW_NOTHING, SHOW_MENU };

static const char *nothing_lines[SCREEN_NOTHING_LINES];
static unsigned nothing_count;
static struct partition_row rows[FASTBOOT_PARTITIONS];
static unsigned row_count;
static char activity[96];
static struct menu_entry menu[SCREEN_MENU_ROWS];
static unsigned menu_system[SCREEN_MENU_ROWS], menu_count, menu_selected;

/* WHAT: for the countdown and the menu, MS of TOTAL milliseconds gone */
static void show(enum shown what, unsigned ms, unsigned total, const char *reason)
{
    unsigned seed = 0;
    if (!surface)
        return;
    unsigned w = (unsigned)IOSurfaceGetWidth(surface), h = (unsigned)IOSurfaceGetHeight(surface);
    struct canvas c = {(uint8_t *)frame, w, h, w * 4};
    if (what == SHOW_COUNTDOWN)
        screen_countdown(&c, ms, total);
    else if (what == SHOW_BOOTLOADER)
        screen_bootloader(&c, reason);
    else if (what == SHOW_FASTBOOT)
        screen_fastboot(&c, reason, activity[0] ? activity : 0, rows, row_count);
    else if (what == SHOW_NOTHING)
        screen_nothing(&c, nothing_lines, nothing_count);
    else if (what == SHOW_MENU)
        screen_menu(&c, menu, menu_count, menu_selected, ms, total);
    else
        screen_starting(&c);
    if (IOSurfaceLock(surface, 0, &seed))
        return;
    uint8_t *base = IOSurfaceGetBaseAddress(surface);
    unsigned long bpr = IOSurfaceGetBytesPerRow(surface);
    for (unsigned r = 0; r < h; r++)
        memcpy(base + r * bpr, frame + r * w, w * 4);
    IOSurfaceUnlock(surface, 0, &seed);
}

static volatile int home_pressed;
/* a tap: where the finger lifted, in portrait pixels */
static volatile int tapped, tap_x, tap_y;

/* a finger of the touch screen: its position, normalised to the upright iPad (the Home button
 * at the bottom, 0 0 the top left), and whether it touches; mask bit 0x2: that changed. A
 * tap is where the finger lifts. */
static void on_finger(void *finger)
{
    if (!(IOHIDEventGetIntegerValue(finger, 0xB0007) & 0x2) || IOHIDEventGetIntegerValue(finger, 0xB0009))
        return;
    tap_x = (int)(IOHIDEventGetFloatValue(finger, 0xB0000) * (float)portrait_w);
    tap_y = (int)(IOHIDEventGetFloatValue(finger, 0xB0001) * (float)portrait_h);
    tapped = 1;
}

/* keyboard events (type 3): usage page 0x0c, usage 0x40 is the Home button, down 1 */
static void on_hid(void *target, void *refcon, void *service, void *event)
{
    (void)target, (void)refcon, (void)service;
    if (IOHIDEventGetType(event) == 11) { /* the touch screen: a hand, its fingers as children */
        const void *fingers = IOHIDEventGetChildren(event);
        if (fingers && CFArrayGetCount(fingers) == 1)
            on_finger((void *)CFArrayGetValueAtIndex(fingers, 0));
        return;
    }
    if (IOHIDEventGetType(event) == 3 && IOHIDEventGetIntegerValue(event, 0x30000) == 0x0c &&
        IOHIDEventGetIntegerValue(event, 0x30001) == 0x40 && IOHIDEventGetIntegerValue(event, 0x30002) == 1)
        home_pressed = 1;
}

static void *hid;

static void hid_open(void)
{
    hid = IOHIDEventSystemCreate(0);
    if (!hid || !IOHIDEventSystemOpen(hid, on_hid, 0, 0, 0)) {
        hid = 0;
        note("daemon: no HID event system: the Home button and the touch screen are not read, the screen is not dimmed");
    }
}

/* The backlight, 0 to 1. At full brightness the iPad draws more than a computer's USB port
 * gives and the battery drains; at DIM it charges. */
#define DIM 0.25f

static void screen_dim(float level)
{
    const void *key = CFStringCreateWithCString(0, "DisplayBrightness", 0x08000100U);
    const void *value = CFNumberCreate(0, 12 /* kCFNumberFloatType */, &level);
    if (hid && key && value && !IOHIDEventSystemSetProperty(hid, key, value))
        note("daemon: the screen could not be dimmed");
    if (key)
        CFRelease(key);
    if (value)
        CFRelease(value);
}

/* the listener on 127.0.0.1:HOLD_PORT, or -1 */
static int hold_open(void)
{
    struct {
        unsigned char len, family;
        unsigned short port;
        unsigned addr;
        char zero[8];
    } a = {16, 2, (unsigned short)((HOLD_PORT >> 8) | ((HOLD_PORT & 0xff) << 8)), 0x0100007fu, {0}};
    int one = 1, fd = socket(2, 1, 0);                     /* AF_INET, SOCK_STREAM */
    if (fd >= 0)
        setsockopt(fd, 0xffff, 0x0004, &one, sizeof(one));  /* SOL_SOCKET, SO_REUSEADDR */
    if (fd < 0 || bind(fd, &a, sizeof(a)) || listen(fd, 4)) {
        if (fd >= 0)
            close(fd);
        note("daemon: cannot listen on 127.0.0.1:%d: ipad-hold does not work", HOLD_PORT);
        return -1;
    }
    return fd;
}

/* a connection waiting on FD within MS milliseconds: answered with LINE and closed; 1 if so */
static int hold_answer(int fd, int ms, const char *line)
{
    struct {
        int fd;
        short events, revents;
    } p = {fd, 1, 0};
    if (fd < 0 || poll(&p, 1, ms) <= 0)
        return 0;
    int c = accept(fd, 0, 0);
    if (c < 0)
        return 0;
    write(c, line, length_of(line));
    close(c);
    return 1;
}

/* the fastboot screen's partitions, with their sizes in MB, or GB with a decimal */
static void partition_rows(void)
{
    static struct fastboot_partition list[FASTBOOT_PARTITIONS];
    row_count = list_partitions(list);
    for (unsigned i = 0; i < row_count; i++) {
        unsigned mb = (unsigned)(list[i].bytes >> 20);
        memcpy(rows[i].name, list[i].name, sizeof(rows[i].name));
        rows[i].writable = list[i].writable;
        if (mb < 1000)
            snprintf(rows[i].size, sizeof(rows[i].size), "%u MB", mb);
        else
            snprintf(rows[i].size, sizeof(rows[i].size), "%u.%u GB", mb >> 10, ((mb & 1023) * 10) >> 10);
    }
}

static int store_file(const char *path, const void *data, size_t n)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    int bad = fd < 0 || write(fd, data, n) != (long)n;
    if (fd >= 0)
        close(fd);
    return bad;
}

/* SSH, on every interface, for new connections: sshd's wrapper turns them away while NO_SSH is
 * there (postinst). launchd is not asked to unload the job: it keeps the port, and the job
 * cannot have it again before a restart. */
static void ssh(int on)
{
    note("daemon: SSH is %s", on ? "on" : "off");
    if (on)
        unlink(NO_SSH);
    else
        store_file(NO_SSH, "", 0);
}

/* what "ipad-boot stop" and its kin left in STOP: 0 nothing, 's' stop, 'f' fastboot, 'h' shell */
static int stop_asked(void)
{
    char word[16];
    long n = read_text(STOP, word, sizeof(word));
    if (n < 0)
        return 0;
    unlink(STOP);
    return word[0] == 'f' ? 'f' : word[0] == 's' && word[1] == 'h' ? 'h' : 's';
}

/* What starts when nobody chooses, among the LISTED systems the menu has room for: the one
 * started last, else the first; 0 when none can start */
static unsigned default_system(int listed)
{
    unsigned n = 0, last = last_system();
    for (int i = 0, rows = 0; i < listed && rows < SCREEN_MENU_ROWS; i++)
        if (systems[i].ok && ++rows && (!n || systems[i].n == last))
            n = systems[i].n;
    return n;
}

/* Bootloader mode, shown and kept, in one of two forms: a shell, with SSH, or, with FASTBOOT,
 * fastboot alone, SSH off. A fastboot command that changes something turns the first into the
 * second; "ipad-boot shell" (fastboot oem shell) and ipad-hold turn it back. LABEL: why,
 * briefly, for the screen; 0 leaves the one shown. */
static int stay(int hold, const char *reason, const char *label, int fastboot)
{
    char line[160], now[sizeof(activity)];
    int shown = 0; /* the fastboot screen, and SSH off */
    if (label && !fastboot)
        show(SHOW_BOOTLOADER, 0, 0, label);
    screen_dim(DIM);
    snprintf(line, sizeof(line), "ipad-bootloader: staying in iOS (%s)\n", reason);
    /* fastboot's program starts beside this one */
    for (int i = 0; fastboot && i < 100 && !exists(FASTBOOT_STATUS); i++)
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, 0);
    for (;;) {
        int asked = stop_asked();
        long n = read_text(FASTBOOT_STATUS, now, sizeof(now));
        if (asked == 'f')
            fastboot = 1, label = label ? label : "Requested by a computer";
        if (asked == 'h')
            fastboot = 0;
        if (n < 0) /* no fastboot on USB: never without SSH too */
            fastboot = 0;
        if (fastboot && !shown) {
            ssh(0);
            partition_rows();
            set_status("fastboot", reason);
        }
        if (fastboot && (!shown || strcmp(now, activity))) {
            memcpy(activity, now, sizeof(activity));
            show(SHOW_FASTBOOT, 0, 0, label);
        }
        if (!fastboot && shown) {
            ssh(1);
            set_status("bootloader", reason);
            show(SHOW_BOOTLOADER, 0, 0, n < 0 ? "Fastboot is not on USB" : "Shell requested");
        }
        shown = fastboot;
        if (hold < 0)
            sleep(1);
        else if (hold_answer(hold, 300, line))
            fastboot = 0;
    }
}

static int daemon_run(void)
{
    struct config c;
    struct state s;
    enum request request = REQUEST_NONE;
    enum mode mode;
    const char *reason;
    char answer[128];
    unsigned failures;

    load_config(&c);
    if (!c.enabled) {
        note("daemon: not enabled in " CONF "; nothing to do");
        set_status("disabled", "enabled is not yes in " CONF);
        return 0;
    }
    mark("daemon started");
    /* A stop file left from before this boot does not count, nor does its fastboot mode. */
    unlink(STOP);
    unlink(NO_SSH);
    load_state(&s);
    failures = s.failures;
    state_evaluate(&s, &c, (long long)time(0));
    unsigned last = last_system();
    /* the helper's request, then each installed launcher's, until one has a request */
    const char *askers[1 + sizeof(launchers) / sizeof(launchers[0])];
    size_t asking = 0;
    if (c.helper[0])
        askers[asking++] = c.helper;
    for (size_t i = 0; i < sizeof(launchers) / sizeof(launchers[0]); i++)
        if (strcmp(c.helper, launchers[i].program) && exists(launchers[i].program))
            askers[asking++] = launchers[i].program;
    /* "ipad-boot reboot bootloader" */
    long asked = read_text(NEXT, answer, sizeof(answer));
    if (asked > 0) {
        unlink(NEXT);
        request = request_parse(&s, answer, (size_t)asked);
    }
    for (size_t k = 0; k < asking && request == REQUEST_NONE; k++) {
        char number[12];
        char *args[] = {(char *)askers[k], "request", last && !k ? number : 0, 0};
        snprintf(number, sizeof(number), "%u", last);
        answer[0] = 0;
        int status = run(args, answer, sizeof(answer));
        if (status == 64) {
            note("daemon: %s has no one-shot requests", askers[k]);
        } else if (status != 0) {
            note("daemon: %s request: exit status %d; ignored", askers[k], status);
        } else {
            request = request_parse(&s, answer, length_of(answer));
            if (request == REQUEST_REPLAYED)
                note("daemon: request token %s was already used; ignored", s.used_token);
            else if (request == REQUEST_UNKNOWN)
                note("daemon: unknown request; ignored");
            else if (request == REQUEST_BOOTLOADER)
                note("daemon: one-shot request for bootloader mode");
            else if (request == REQUEST_POWEROFF)
                note("daemon: one-shot request to power off");
            else if (request == REQUEST_OK)
                note("daemon: Linux ran and restarted on purpose; no failed start is counted");
        }
    }
    if (s.failures > failures)
        note("daemon: iOS is back less than %u s after the last automatic start: %u failed in a row", c.min_uptime,
             s.failures);
    save_state(&s);
    mark("requests read");
    mode = decide(&c, &s, request, &reason);
    if (mode != MODE_POWEROFF) {
        screen_open();
        hid_open();
    }
    int hold = mode == MODE_POWEROFF ? -1 : hold_open();
    if (mode == MODE_POWEROFF) {
        /* iOS's own shutdown: its FTL writes a context set, then the PMU
         * powers the iPad off */
        char *args[] = {"/sbin/halt", 0};
        note("daemon: powering off: %s", reason);
        set_status("poweroff", reason);
        sync();
        int status = run(args, 0, 0);
        note("daemon: /sbin/halt: exit status %d; staying in bootloader mode", status);
        set_status("bootloader", "/sbin/halt failed");
        return 1;
    }
    if (mode == MODE_BOOTLOADER) {
        note("daemon: bootloader mode: %s (failures %u of %u)", reason, s.failures, c.max_failures);
        set_status("bootloader", reason);
        return stay(hold, reason, request == REQUEST_BOOTLOADER ? asked > 0 ? "Requested by a computer" : "Requested by Linux"
                                  : s.failures >= c.max_failures ? "Too many failed boots"
                                                                  : "No Linux installed",
                    request == REQUEST_BOOTLOADER);
    }

    /* the systems on the flash, when the helper lists them */
    unsigned chosen = 0;
    int listed = list_systems(c.helper);
    menu_count = 0;
    for (int i = 0; i < listed; i++) {
        note("daemon: %s %s", systems[i].ok ? "can start" : "cannot start", systems[i].line);
        if (systems[i].ok && menu_count < SCREEN_MENU_ROWS) {
            menu[menu_count].title = systems[i].title;
            menu[menu_count].detail = systems[i].subtitle;
            menu_system[menu_count++] = systems[i].n;
        }
    }
    if (listed >= 0 && !menu_count) {
        nothing_count = 0;
        for (int i = 0; i < listed && nothing_count < SCREEN_NOTHING_LINES; i++)
            nothing_lines[nothing_count++] = systems[i].line;
        note("daemon: bootloader mode: nothing to boot (no partition holds an ext4 with /boot/payload.bin)");
        set_status("bootloader", "nothing to boot: no partition holds an ext4 with /boot/payload.bin");
        show(SHOW_NOTHING, 0, 0, 0);
        return stay(hold, "nothing to boot", 0, 0);
    }
    menu_selected = 0;
    chosen = default_system(listed);
    for (unsigned i = 0; i < menu_count; i++)
        if (menu_system[i] == chosen)
            menu_selected = i;

    set_status("window", "escape window open: the Home button, ipad-hold or ipad-boot stop keeps iOS up");
    note("daemon: escape window of %u s; the Home button, ipad-hold or ipad-boot stop keeps iOS up%s", c.window,
         menu_count > 1 ? "; a tap on the menu starts that system" : "");
    mark("countdown starts");
    tapped = 0;
    unsigned long long start = now_ms();
    for (unsigned total = c.window * 1000;;) {
        unsigned long long gone = now_ms() - start;
        unsigned ms = gone > total ? total : (unsigned)gone;
        if (menu_count > 1)
            show(SHOW_MENU, ms, total, 0);
        else
            show(SHOW_COUNTDOWN, ms, total, 0);
        if (menu_count > 1 && tapped) {
            int row = screen_menu_hit(&(struct canvas){0, portrait_h, portrait_w, 0}, menu_count, tap_x, tap_y);
            tapped = 0;
            if (row >= 0) {
                menu_selected = (unsigned)row;
                chosen = menu_system[row];
                note("daemon: %s chosen on the screen", menu[row].title);
                show(SHOW_MENU, total, total, 0);
                break;
            }
        }
        const char *why = 0, *label = 0;
        int stopped = stop_asked();
        if (stopped) {
            why = stopped == 'f' ? "stopped by fastboot over USB" : "stopped by ipad-boot stop";
            label = stopped == 'f' ? "Requested by a computer" : "Stopped by ipad-boot stop";
        } else if (home_pressed) {
            why = "stopped with the Home button", label = "Home button pressed";
        } else if (hold_answer(hold, 0, "ipad-bootloader: staying in iOS\n")) {
            why = "stopped by ipad-hold over USB", label = "Stopped by ipad-hold";
        }
        if (why) {
            note("daemon: bootloader mode: %s", why);
            set_status("bootloader", why);
            return stay(hold, why, label, stopped == 'f');
        }
        if (ms >= total)
            break;
        /* a moment in which the run loop delivers the Home button's events */
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, 0);
    }
    if (hold >= 0)
        close(hold);
    show(SHOW_STARTING, 0, 0, 0);
    mark("countdown over");

    state_started(&s, (long long)time(0));
    if (save_state(&s)) {
        set_status("bootloader", "the state file cannot be written");
        return 1;
    }
    set_status("booting", "the helper is starting Linux");
    if (helper_boot(c.helper, chosen)) {
        state_boot_failed(&s);
        save_state(&s);
        note("daemon: bootloader mode: the helper did not start Linux (failures %u of %u)", s.failures,
             c.max_failures);
        set_status("bootloader", "the helper did not start Linux");
        return 1;
    }
    mark("helper returned");
    set_status("linux", "the helper started Linux");
    return 0;
}

/* The dock UART as a terminal for an interactive shell: 8N1 at
 * CONSOLE_BAUD, no flow control (the dock has no handshake lines), modem
 * lines ignored, canonical input with echo and signals, CR to NL in and NL
 * to CR NL out; bash's line editor switches to raw input itself. IXON stays
 * off: the iAP UART driver rejects it, and TIOCSETA then fails as a whole
 * (EINVAL). */
static int console_tty(int fd)
{
    struct termios t;
    if (ioctl(fd, TIOCGETA, &t))
        return -1;
    t.c_iflag = 0x0002 | 0x0100 | 0x2000; /* BRKINT ICRNL IMAXBEL */
    t.c_oflag = 0x0001 | 0x0002;                   /* OPOST ONLCR */
    t.c_cflag = 0x0300 | 0x0800 | 0x4000 | 0x8000; /* CS8 CREAD HUPCL CLOCAL */
    /* ECHOKE ECHOE ECHOK ECHO ECHOCTL ISIG ICANON IEXTEN */
    t.c_lflag = 0x0001 | 0x0002 | 0x0004 | 0x0008 | 0x0040 | 0x0080 | 0x0100 | 0x0400;
    for (unsigned i = 0; i < sizeof(t.c_cc); i++)
        t.c_cc[i] = 0xff; /* _POSIX_VDISABLE */
    t.c_cc[0] = 0x04;      /* VEOF ^D */
    t.c_cc[3] = 0x7f;      /* VERASE DEL */
    t.c_cc[4] = 0x17;      /* VWERASE ^W */
    t.c_cc[5] = 0x15;      /* VKILL ^U */
    t.c_cc[6] = 0x12;      /* VREPRINT ^R */
    t.c_cc[8] = 0x03;      /* VINTR ^C */
    t.c_cc[9] = 0x1c;      /* VQUIT ^\ */
    t.c_cc[10] = 0x1a;     /* VSUSP ^Z */
    t.c_cc[12] = 0x11;     /* VSTART ^Q */
    t.c_cc[13] = 0x13;     /* VSTOP ^S */
    t.c_cc[14] = 0x16;     /* VLNEXT ^V */
    t.c_cc[15] = 0x0f;     /* VDISCARD ^O */
    t.c_cc[16] = 1;        /* VMIN */
    t.c_cc[17] = 0;        /* VTIME */
    t.c_cc[18] = 0x14;     /* VSTATUS ^T */
    t.c_ispeed = t.c_ospeed = CONSOLE_BAUD;
    if (ioctl(fd, TIOCSETA, &t))
        return -1;
    int both = 3; /* FREAD | FWRITE */
    ioctl(fd, TIOCFLUSH, &both);
    return 0;
}

static int console(void)
{
    static const char banner[] = "\r\n\r\nipad-bootloader rescue console on " DEVICE_NAME
                                 " (" CONSOLE_TTY ", 9600 8N1); try: ipad-boot status\r\n";
    char *env[] = {PATH_ENV, "HOME=/var/root", "SHELL=/bin/bash", "TERM=vt100", "USER=root", "LOGNAME=root", 0};
    char *bash[] = {"bash", "-l", 0}, *sh[] = {"sh", "-l", 0};
    /* O_NONBLOCK: the open does not wait for carrier; cleared below. */
    int fd = open(CONSOLE_TTY, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        note("console: cannot open " CONSOLE_TTY " (error %d); is iapd still running?", *__error());
        sleep(10);
        return 1;
    }
    if (console_tty(fd))
        note("console: cannot set up " CONSOLE_TTY " (error %d)", *__error());
    fcntl(fd, F_SETFL, 0);
    /* launchd's jobs may already lead their session: setsid fails then, and
     * the terminal can still become the controlling one. */
    setsid();
    if (ioctl(fd, TIOCSCTTY, 0))
        note("console: " CONSOLE_TTY " is not the controlling terminal (error %d)", *__error());
    dup2(fd, 0);
    dup2(fd, 1);
    dup2(fd, 2);
    if (fd > 2)
        close(fd);
    write(1, banner, sizeof(banner) - 1);
    chdir("/var/root");
    execve("/bin/bash", bash, env);
    execve("/bin/sh", sh, env);
    note("console: no shell (error %d)", *__error());
    sleep(10);
    return 1;
}

/* The last TAIL_LINES lines of the log. */
static void show_log(void)
{
    int fd = open(LOG, O_RDONLY), lines = 0;
    long long end;
    long n = 0, r, start;
    if (fd < 0) {
        out("log: none yet\n");
        return;
    }
    end = lseek(fd, 0, 2);
    lseek(fd, end > (long long)(sizeof(text) - 1) ? end - (long long)(sizeof(text) - 1) : 0, 0);
    while ((size_t)n < sizeof(text) - 1 && (r = read(fd, text + n, sizeof(text) - 1 - (size_t)n)) > 0)
        n += r;
    close(fd);
    start = n;
    while (start > 0 && lines <= TAIL_LINES)
        if (text[--start] == '\n' && start != n - 1)
            ++lines;
    if (lines > TAIL_LINES)
        ++start;
    out("log (" LOG "):\n");
    write(1, text + start, (size_t)(n - start));
}

static int status(void)
{
    struct config c;
    struct state s;
    char line[400];
    long n;
    load_config(&c);
    load_state(&s);
    snprintf(line, sizeof(line), "config (" CONF "): enabled=%s helper=%s window=%u min_uptime=%u max_failures=%u\n",
             c.enabled ? "yes" : "no", c.helper[0] ? c.helper : "(none)", c.window, c.min_uptime, c.max_failures);
    out(line);
    if (s.started)
        snprintf(line, sizeof(line), "state: failures=%u last_start=%ld used_token=%s\n", s.failures,
                 (long)s.last_start, s.used_token[0] ? s.used_token : "(none)");
    else
        snprintf(line, sizeof(line), "state: failures=%u used_token=%s\n", s.failures,
                 s.used_token[0] ? s.used_token : "(none)");
    out(line);
    n = read_text(STATUS, text, sizeof(text));
    out("current (" STATUS "):\n");
    out(n > 0 ? text : "mode=unknown (the daemon has not run since the last restart)\n");
    show_log();
    return 0;
}

static int stop_with(const char *word)
{
    if (store_file(STOP, word, length_of(word))) {
        out("cannot write " STOP "\n");
        return 1;
    }
    return 0;
}

static int stop(void)
{
    if (stop_with("stop\n"))
        return 1;
    say("stop: the daemon stays in bootloader mode if its escape window is still open");
    return 0;
}

static int shell(void)
{
    unlink(NO_SSH); /* the daemon does so too, if it runs */
    if (stop_with("shell\n"))
        return 1;
    say("shell: iOS stays up with SSH; fastboot mode ends");
    return 0;
}

static const char *argument; /* the command's argument, if any */
static const char *argument2, *argument3; /* "dump" */

static int boot(void)
{
    struct config c;
    struct state s;
    unsigned n = 0;
    int code, count;
    load_config(&c);
    find_helper(&c);
    if (!c.helper[0]) {
        out("no helper in " CONF "\n");
        return 1;
    }
    if (argument) {
        char number[12];
        count = list_systems(c.helper);
        int found = -1, best = 0, close = 0;
        for (int i = 0; i < count && best < 2; i++) {
            snprintf(number, sizeof(number), "%u", systems[i].n);
            int partition = name_match(argument, systems[i].partition), title = name_match(argument, systems[i].title);
            int match = !strcmp(argument, number) ? 2 : partition > title ? partition : title;
            if (match)
                found = i, best = match, close++;
        }
        if (!best || (best == 1 && close > 1)) {
            out(best ? "several systems have that name but for its case\n"
                     : "no such system: ipad-boot systems lists them\n");
            return 64;
        }
        if (!systems[found].ok) {
            say("boot: cannot start %s", systems[found].line);
            return 1;
        }
        n = systems[found].n;
    } else {
        n = default_system(list_systems(c.helper));
    }
    load_state(&s);
    s.failures = 0;
    s.started = 0;
    if (save_state(&s))
        return 1;
    say("boot: failures reset; starting Linux with %s boot", n && launcher_of(n) ? launcher_of(n) : c.helper);
    set_status("booting", "ipad-boot boot");
    code = helper_boot(c.helper, n);
    set_status(code ? "bootloader" : "linux", code ? "the helper did not start Linux" : "ipad-boot boot");
    if (code)
        say("boot: the helper did not start Linux (exit status %d); see its log", code);
    return code ? 1 : 0;
}

/* RAM_HELPER with ARGS, on this command's own input and outputs; its exit status */
static int helper_here(char *const args[])
{
    char *env[] = {PATH_ENV, 0};
    int status = 0, child = fork();
    if (child == 0) {
        execve(args[0], args, env);
        _exit(127);
    }
    while (child > 0 && waitpid(child, &status, 0) < 0)
        if (*__error() != EINTR)
            return 1;
    return child < 0 || (status & 0x7f) ? 1 : (status >> 8) & 0xff;
}

/* A payload file, once: no state changes, so the next restart starts as before. */
static int ram(void)
{
    char *args[] = {RAM_HELPER, "ram", (char *)argument, 0};
    if (!argument) {
        out("usage: ipad-boot ram FILE, FILE a payload.bin on the iPad\n");
        return 64;
    }
    boot_complete();
    say("ram: starting %s from RAM, once", argument);
    int code = helper_here(args);
    if (code)
        say("ram: not started (exit status %d)", code);
    else
        set_status("linux", "ipad-boot ram");
    return code ? 1 : 0;
}

static int partitions(void)
{
    char *args[] = {RAM_HELPER, "partitions", 0};
    return helper_here(args);
}

static int dump(void)
{
    char *args[] = {RAM_HELPER, "dump", (char *)argument, (char *)argument2, (char *)argument3, 0};
    if (!argument) {
        out("usage: ipad-boot dump PARTITION [OFFSET BYTES] > FILE, PARTITION a number or a name\n");
        return 64;
    }
    return helper_here(args);
}

/* Restarts iOS, with "bootloader" staying in it once; or powers off. */
static int restart(void)
{
    int off = argument && !strcmp(argument, "poweroff"), stay_once = argument && !strcmp(argument, "bootloader");
    char *args[] = {off ? "/sbin/halt" : "/sbin/reboot", 0};
    if (argument && !off && !stay_once) {
        out("usage: ipad-boot reboot [bootloader|poweroff]\n");
        return 64;
    }
    if (stay_once && ((mkdir(STATE_DIR, 0755) && *__error() != EEXIST) || write_file(NEXT, "bootloader\n", 11))) {
        say("reboot: cannot write %s", NEXT);
        return 1;
    }
    say("reboot: %s", off ? "powering off" : stay_once ? "restarting; iOS stays up once" : "restarting");
    /* after this command's caller has its answer */
    int child = fork();
    if (child == 0) {
        setsid();
        int null = open("/dev/null", O_RDWR);
        for (int fd = 0; fd < 3; fd++)
            dup2(null, fd);
        sleep(1);
        sync();
        run(args, 0, 0);
        _exit(0);
    }
    return child < 0;
}

static int flash(void)
{
    char *args[] = {RAM_HELPER, "write", (char *)argument, 0};
    if (!argument) {
        out("usage: ipad-boot flash PARTITION < IMAGE, PARTITION a number or a name\n");
        return 64;
    }
    return helper_here(args);
}

static int erase(void)
{
    char *args[] = {RAM_HELPER, "erase", (char *)argument, 0};
    if (!argument) {
        out("usage: ipad-boot erase PARTITION, PARTITION a number or a name\n");
        return 64;
    }
    return helper_here(args);
}

/* ---- fastboot over USB --------------------------------------------------------------- */

static unsigned char *fastboot_buffer(size_t size)
{
    static unsigned char *p;
    if (!p)
        p = malloc(FASTBOOT_DOWNLOAD_MAX);
    return size <= FASTBOOT_DOWNLOAD_MAX ? p : 0;
}

/* the UDID, the serial number iOS has on USB; empty when it does not read */
static const char *udid(void)
{
    static char text_udid[48];
    if (!text_udid[0]) {
        void *library = dlopen("/usr/lib/libMobileGestalt.dylib", 1);
        const void *(*ask)(const void *) = library ? (const void *(*)(const void *))dlsym(library, "MGCopyAnswer") : 0;
        const void *key = CFStringCreateWithCString(0, "UniqueDeviceID", 0x08000100U);
        const void *value = ask && key ? ask(key) : 0;
        if (!value || !CFStringGetCString(value, text_udid, sizeof(text_udid), 0x08000100U))
            text_udid[0] = 0;
        if (value)
            CFRelease(value);
        if (key)
            CFRelease(key);
    }
    return text_udid;
}

/* KEY's value in the battery's registry entry; 0 when it does not read */
static int battery(const char *key, char *value, size_t size)
{
    static char lines[8192];
    if (ioreg_text("IOPMPowerSource", lines, sizeof(lines)))
        return 0;
    for (const char *p = lines; *p;) {
        const char *k = key;
        size_t n = 0;
        while (*k && *p == *k)
            p++, k++;
        if (!*k && *p == '=') {
            for (p++; *p && *p != '\n' && n < size - 1; p++)
                value[n++] = *p;
            value[n] = 0;
            return 1;
        }
        while (*p && *p != '\n')
            p++;
        if (*p)
            p++;
    }
    return 0;
}

static unsigned number_of(const char *s)
{
    unsigned n = 0;
    while (*s >= '0' && *s <= '9')
        n = n * 10 + (unsigned)(*s++ - '0');
    return n;
}

/* the battery's charge in percent, without a division */
static unsigned charge(void)
{
    char value[24];
    unsigned now = battery("CurrentCapacity", value, sizeof(value)) ? number_of(value) : 0, percent = 0;
    unsigned full = battery("MaxCapacity", value, sizeof(value)) ? number_of(value) : 0;
    while (full && percent < 100 && now * 100 >= full * (percent + 1))
        percent++;
    return percent;
}

static const char *const fastboot_vars[] = {
    "version", "product", "serialno", "hw-revision", "version-bootloader", "version-os", "secure", "unlocked",
    "is-userspace", "slot-count", "current-slot", "max-download-size", "max-fetch-size", "max-ram-boot-size",
    "logical-block-size", "erase-block-size", "battery-voltage", "battery-soc", "battery-soc-ok", "battery-current",
    "default-system", "failed-starts", "countdown", 0};

static int fastboot_var(const char *name, char *value, size_t size)
{
    static const char *const fixed[][2] = {
        {"version", "0.4"}, {"product", DEVICE_NAME}, {"hw-revision", DEVICE_BOARD},
        {"version-os", "iOS " DEVICE_IOS " (" DEVICE_BUILD ")"}, {"secure", "no"}, {"unlocked", "yes"},
        {"is-userspace", "no"}, {"slot-count", "0"}, {"current-slot", ""}, {"logical-block-size", "0x1000"},
        {"erase-block-size", "0x1000"},
    };
    struct config c;
    struct state s;
    for (size_t i = 0; i < sizeof(fixed) / sizeof(fixed[0]); i++)
        if (!strcmp(name, fixed[i][0]))
            return snprintf(value, size, "%s", fixed[i][1]), 1;
    if (!strcmp(name, "serialno"))
        return snprintf(value, size, "%s", udid()), 1;
    if (!strcmp(name, "version-bootloader")) {
        char version[32];
        long n = read_text(VERSION_FILE, version, sizeof(version));
        while (n > 0 && version[n - 1] == '\n')
            version[--n] = 0;
        return snprintf(value, size, "ipad-bootloader %s", n > 0 ? version : "(unknown)"), 1;
    }
    if (!strcmp(name, "max-download-size"))
        return snprintf(value, size, "0x%x", FASTBOOT_DOWNLOAD_MAX), 1;
    if (!strcmp(name, "max-fetch-size"))
        return snprintf(value, size, "0x%x", FASTBOOT_FETCH_MAX), 1;
    if (!strcmp(name, "max-ram-boot-size"))
        return snprintf(value, size, "0x%x", PAYLOAD_MAX), 1;
    if (!strcmp(name, "battery-voltage"))
        return battery("Voltage", value, size);
    if (!strcmp(name, "battery-current"))
        return battery("InstantAmperage", value, size);
    if (!strcmp(name, "battery-soc"))
        return snprintf(value, size, "%u", charge()), 1;
    if (!strcmp(name, "battery-soc-ok"))
        return snprintf(value, size, "%s", charge() >= 15 ? "yes" : "no"), 1;
    load_config(&c);
    load_state(&s);
    if (!strcmp(name, "default-system"))
        return snprintf(value, size, "%u", default_system(list_systems(c.helper))), 1;
    if (!strcmp(name, "failed-starts"))
        return snprintf(value, size, "%u of %u", s.failures, c.max_failures), 1;
    if (!strcmp(name, "countdown"))
        return snprintf(value, size, "%u", c.window), 1;
    return 0;
}

/* fastboot_ops.run: the command's standard output goes to OUT with its errors, or, when OUT is
 * 0, SIZE bytes of it to the computer, which is owed all of them whatever happens */
static int fastboot_run(const char *const args[], const void *in, size_t n, char *into, size_t size)
{
    static char chunk[64 << 10];
    char *env[] = {PATH_ENV, 0};
    int from[2], to[2], status = 0, gone = 0;
    size_t got = 0;
    long r = 0;
    if (into)
        into[0] = 0;
    if (pipe(from))
        return -1;
    if (in && pipe(to)) {
        close(from[0]), close(from[1]);
        return -1;
    }
    int child = fork();
    if (child == 0) {
        int null = open("/dev/null", O_RDWR);
        signal(13, 0); /* SIGPIPE, SIG_DFL */
        dup2(in ? to[0] : null, 0);
        dup2(from[1], 1);
        dup2(into ? from[1] : null, 2);
        for (int fd = 3; fd < 32; fd++)
            close(fd);
        execve("/usr/libexec/ipad-boot", (char *const *)args, env);
        _exit(127);
    }
    close(from[1]);
    if (in) {
        const char *p = in;
        close(to[0]);
        while (n && (r = write(to[1], p, n)) > 0)
            p += r, n -= (size_t)r;
        close(to[1]);
    }
    while (child > 0) {
        char *at = into && got < size - 1 ? into + got : chunk;
        size_t room = into && got < size - 1 ? size - 1 - got : sizeof(chunk);
        r = read(from[0], at, room);
        if (r < 0 && *__error() == EINTR)
            continue;
        if (r <= 0)
            break;
        if (into) {
            if (at != chunk)
                got += (size_t)r;
        } else {
            size_t k = (size_t)r < size - got ? (size_t)r : size - got;
            gone = gone || usb_function_write(chunk, k);
            got += k;
        }
    }
    close(from[0]);
    if (into)
        into[got] = 0;
    int whole = into || got == size;
    for (size_t i = 0; !whole && i < sizeof(chunk); i++)
        chunk[i] = 0;
    while (!into && got < size && !gone) {
        size_t k = size - got < sizeof(chunk) ? size - got : sizeof(chunk);
        gone = usb_function_write(chunk, k);
        got += k;
    }
    if (child < 0)
        return -1;
    while ((r = waitpid(child, &status, 0)) < 0 && *__error() == EINTR)
        ;
    if (gone)
        return -1;
    return r != child || (status & 0x7f) || !whole ? 1 : (status >> 8) & 0xff;
}

static const char *fastboot_store(const unsigned char *p, size_t n)
{
    static const char path[] = "/var/run/ipad-boot-ram.bin";
    return store_file(path, p, n) ? 0 : path;
}

static const unsigned char *fastboot_trampoline(void)
{
    static unsigned char page[4097];
    return read_text(LOADER_DIR "/trampoline.bin", (char *)page, sizeof(page)) == 4096 ? page : 0;
}

static void fastboot_busy(const char *what)
{
    static int shown = -1;
    if (!what && !shown)
        return;
    shown = !!what;
    store_file(FASTBOOT_STATUS, what ? what : "", what ? length_of(what) : 0);
    if (what && !exists(STOP)) /* a countdown that runs ends in bootloader mode */
        store_file(STOP, "fastboot\n", 9);
}

/* The fastboot device. When it cannot be, ptpd takes the interface it would have had: iOS is
 * not on USB without either, and ipad-ssh and ipad-hold need it. */
static int fastboot(void)
{
    static const struct fastboot_ops fastboot_ops = {
        usb_function_read, usb_function_write, fastboot_buffer, fastboot_var, fastboot_vars, list_partitions,
        fastboot_run, fastboot_store, fastboot_trampoline, fastboot_busy};
    char tries[8];
    int code = 0;
    long n = read_text(FASTBOOT_TRIES, tries, sizeof(tries));
    const char *failed = "starting: it ended three times";
    signal(13, (void (*)(int))1); /* SIGPIPE, SIG_IGN */
    if (n < 3) {
        store_file(FASTBOOT_TRIES, "xxx", (size_t)(n < 0 ? 1 : n + 1));
        failed = usb_function_open(&code);
    }
    if (failed) {
        char *args[] = {LAUNCHCTL, "load", "-F", PTPD_PLIST, 0};
        unlink(FASTBOOT_STATUS);
        note("fastboot: not on USB: %s failed (0x%x); ptpd takes its place", failed, (unsigned)code);
        run(args, 0, 0);
        return 0;
    }
    unlink(FASTBOOT_TRIES);
    note("fastboot: on USB");
    store_file(FASTBOOT_STATUS, "", 0);
    for (;;) {
        fastboot_serve(&fastboot_ops); /* until there is no computer */
        sleep(1);
    }
}

static int list(void)
{
    struct config c;
    char line[300];
    int count;
    load_config(&c);
    find_helper(&c);
    if (!c.helper[0]) {
        out("no helper in " CONF "\n");
        return 1;
    }
    count = list_systems(c.helper);
    if (count < 0) {
        snprintf(line, sizeof(line), "%s does not list systems: it starts the one it knows\n", c.helper);
        out(line);
        return 0;
    }
    if (!count)
        out("no partition holds an ext4 file system\n");
    for (int i = 0; i < count; i++) {
        snprintf(line, sizeof(line), "%u  %-10s %-16s %s\n", systems[i].n, systems[i].ok ? "can start" : "cannot",
                 systems[i].title, systems[i].ok ? systems[i].subtitle : systems[i].line);
        out(line);
    }
    snprintf(line, sizeof(line), "last started: %u\n", last_system());
    out(line);
    return 0;
}

static int reset(void)
{
    struct state s;
    load_state(&s);
    s.failures = 0;
    s.used_token[0] = 0;
    if (save_state(&s))
        return 1;
    say("reset: failures=0, used_token cleared");
    return 0;
}

/* Sets key=value in the configuration file. */
static int config_set(const char *key, const char *value)
{
    long n = read_text(CONF, text, sizeof(text));
    size_t m = text_set(text, n < 0 ? 0 : (size_t)n, key, value, edited, sizeof(edited));
    if (!m || write_file(CONF, edited, m)) {
        say("cannot write %s", CONF);
        return -1;
    }
    return 0;
}

/* launchctl verb -w path; 0 when it succeeded. */
static int launchctl(const char *verb, const char *path)
{
    char *args[] = {LAUNCHCTL, (char *)verb, "-w", (char *)path, 0};
    int code = run(args, 0, 0);
    say("launchctl %s -w %s: %s", verb, path, code ? "failed" : "done");
    return code ? 1 : 0;
}

/* launchd has no job LABEL: iOS does not load every plist on every model (a Wi-Fi iPad skips
 * CommCenter's), and launchctl then fails to unload it */
static int not_loaded(const char *label)
{
    char output[64];
    char *args[] = {LAUNCHCTL, "list", (char *)label, 0};
    return run(args, output, sizeof(output)) != 0;
}

/* launchctl verb -w on each listed job whose plist exists, in list order,
 * or in reverse order when backwards. The number of failures. */
static int each_listed(const char *verb, int backwards)
{
    static char labels[LIST_MAX][TOKEN_MAX + 1];
    static const char *failed[LIST_MAX];
    char path[256];
    size_t at = 0, count = 0;
    long n = read_text(DISABLE_LIST, text, sizeof(text));
    int errors = 0;
    if (n < 0) {
        say("cannot read %s", DISABLE_LIST);
        return 1;
    }
    while (count < LIST_MAX && list_next(text, (size_t)n, &at, labels[count], sizeof(labels[count]))) {
        if (!labels[count][0])
            say("%s: an invalid line is skipped", DISABLE_LIST);
        else if (label_protected(labels[count]))
            say("%s: %s must never be disabled; skipped", DISABLE_LIST, labels[count]);
        else
            ++count;
    }
    for (size_t k = 0; k < count; k++) {
        const char *label = labels[backwards ? count - 1 - k : k];
        snprintf(path, sizeof(path), SYSTEM_DAEMONS "%s.plist", label);
        if (!exists(path))
            note("%s: no %s; skipped", verb, path);
        else if (launchctl(verb, path))
            failed[errors++] = label;
    }
    /* once all are done: two plists may share a label, of which a model loads one */
    for (int k = errors; !backwards && k-- > 0;)
        if (not_loaded(failed[k])) {
            say("%s: not loaded on this iPad, so nothing to turn off", failed[k]);
            errors--;
        }
    return errors;
}

static int enable(void)
{
    static const char *const helpers[] = HELPERS;
    struct config c;
    int errors;
    load_config(&c);
    if (config_set("enabled", "yes"))
        return 1;
    for (size_t i = 0; !c.helper[0] && i < sizeof(helpers) / sizeof(helpers[0]); i++)
        if (exists(helpers[i])) {
            if (config_set("helper", helpers[i]))
                return 1;
            say("enable: helper=%s", helpers[i]);
            break;
        }
    load_config(&c);
    if (!c.helper[0])
        say("enable: no helper found; set helper= in " CONF);
    errors = each_listed("unload", 0);
    errors += launchctl("load", CONSOLE_PLIST);
    /* fastboot provides the USB interface that was ptpd's */
    errors += launchctl("unload", PTPD_PLIST);
    errors += launchctl("load", FASTBOOT_PLIST);
    say("enable: bootloader mode is on; from the next restart iOS starts without its user interface and "
        "starts Linux after a %u s escape window", c.window);
    return errors ? 1 : 0;
}

static int disable(void)
{
    int errors;
    if (config_set("enabled", "no"))
        return 1;
    errors = each_listed("load", 1);
    errors += launchctl("unload", FASTBOOT_PLIST);
    errors += launchctl("load", PTPD_PLIST);
    say("disable: bootloader mode is off; the home screen is back, and stays from the next restart");
    /* Last: when run from the console, this ends the shell that runs it. */
    errors += launchctl("unload", CONSOLE_PLIST);
    return errors ? 1 : 0;
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        int (*run)(void);
    } commands[] = {
        {"daemon", daemon_run}, {"console", console}, {"status", status}, {"stop", stop},         {"shell", shell},
        {"boot", boot},         {"reset", reset},     {"enable", enable}, {"disable", disable},
        {"systems", list},    {"ram", ram},           {"partitions", partitions},
        {"dump", dump},       {"reboot", restart},    {"flash", flash},   {"erase", erase},
        {"fastboot", fastboot},
    };
    openlog("ipad-boot", 0x01, 3 << 3); /* LOG_PID, LOG_DAEMON */
    if ((argc == 3 && (!strcmp(argv[1], "boot") || !strcmp(argv[1], "ram") || !strcmp(argv[1], "reboot") ||
                       !strcmp(argv[1], "flash") || !strcmp(argv[1], "erase"))) ||
        ((argc == 3 || argc == 5) && !strcmp(argv[1], "dump")))
        argument = argv[2];
    if (argument && argc == 5)
        argument2 = argv[3], argument3 = argv[4];
    if (argc == 2 || argument)
        for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++)
            if (!strcmp(argv[1], commands[i].name))
                return commands[i].run();
    out("usage: ipad-boot status|systems|stop|shell|boot [SYSTEM]|reset|enable|disable\n"
        "       ipad-boot ram FILE|partitions|dump PARTITION [OFFSET BYTES]|reboot [bootloader|poweroff]\n"
        "       ipad-boot flash PARTITION < IMAGE|erase PARTITION\n"
        "       (daemon, console and fastboot are run by launchd)\n");
    return 64;
}
