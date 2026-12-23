/* SPDX-License-Identifier: GPL-2.0-only */
#include "fastboot.h"
#include "bootlogic.h"

extern int snprintf(char *, size_t, const char *, ...);
extern int strcmp(const char *, const char *);
extern void *memcpy(void *, const void *, size_t);
extern void *memset(void *, int, size_t);

static size_t length_of(const char *s)
{
    size_t n = 0;
    while (s[n])
        ++n;
    return n;
}

/* what follows PREFIX in S, or 0 */
static const char *after(const char *s, const char *prefix)
{
    while (*prefix)
        if (*s++ != *prefix++)
            return 0;
    return s;
}

/* ---- the payload --------------------------------------------------------------------- */

enum { TRAMPOLINE = 4096, IRD1 = TRAMPOLINE - 16 };
#define INITRD_PHYS 0x48000000u

static unsigned le32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (unsigned)p[3] << 24; }
static unsigned be32(const unsigned char *p) { return (unsigned)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void put_le32(unsigned char *p, unsigned v) { p[0] = v, p[1] = v >> 8, p[2] = v >> 16, p[3] = v >> 24; }
static void put_be32(unsigned char *p, unsigned v) { p[3] = v, p[2] = v >> 8, p[1] = v >> 16, p[0] = v >> 24; }

static int is_zimage(const unsigned char *p, size_t n) { return n >= 0x30 && le32(p + 0x24) == 0x016f2818; }

/* START and END into /chosen's linux,initrd-start and -end; 1 when both were there */
static int set_initrd(unsigned char *t, size_t n, unsigned start, unsigned end)
{
    size_t p, strings;
    unsigned depth = 0, chosen = 0, found = 0;
    if (n < 40 || be32(t) != 0xd00dfeed)
        return 0;
    p = be32(t + 8), strings = be32(t + 12);
    while (p <= n - 4) {
        unsigned token = be32(t + p);
        p += 4;
        if (token == 1) {
            const char *name = (const char *)t + p;
            size_t k = 0;
            while (p + k < n && name[k])
                k++;
            if (p + k >= n)
                return 0;
            if (++depth == 2 && !strcmp(name, "chosen"))
                chosen = 1;
            p = (p + k + 4) & ~(size_t)3;
        } else if (token == 2) {
            if (!depth || (depth-- == 2 && chosen))
                break;
        } else if (token == 3) {
            unsigned len, at;
            if (p > n - 8)
                return 0;
            len = be32(t + p), at = be32(t + p + 4);
            p += 8;
            if (len > n - p)
                return 0;
            /* the longest of the two names and its end */
            if (chosen && depth == 2 && len == 4 && strings < n && at < n - strings && n - strings - at >= 19) {
                const char *name = (const char *)t + strings + at;
                if (!strcmp(name, "linux,initrd-start"))
                    put_be32(t + p, start), found |= 1;
            }
            if (chosen && depth == 2 && len == 4 && strings < n && at < n - strings && n - strings - at >= 17) {
                const char *name = (const char *)t + strings + at;
                if (after(name, "linux,initrd-end") && !name[16])
                    put_be32(t + p, end), found |= 2;
            }
            p = (p + len + 3) & ~(size_t)3;
        } else if (token != 4) {
            break;
        }
    }
    return found == 3;
}

size_t fastboot_payload(const unsigned char *image, size_t n, const unsigned char trampoline[4096], unsigned char *out,
                        size_t max, const char **why)
{
    const unsigned char *kernel = image, *ramdisk = 0, *tree = 0;
    size_t kernel_n = n, ramdisk_n = 0, tree_n = 0, at;
    if (n >= 8 && after((const char *)image, "ANDROID!")) {
        unsigned page, version, sizes[4], k;
        size_t from;
        const unsigned char *part[4];
        *why = "the boot image is truncated";
        if (n < 1660)
            return 0;
        page = le32(image + 36), version = le32(image + 40);
        *why = "the boot image's header version is not 0, 1 or 2";
        if (version > 2)
            return 0;
        *why = "the boot image's page size is not valid";
        if (page < 2048 || page > 65536 || page & (page - 1))
            return 0;
        /* the kernel, the RAM disk, the second stage, the recovery DTBO, each in whole pages;
         * then the device tree */
        sizes[0] = le32(image + 8), sizes[1] = le32(image + 16), sizes[2] = le32(image + 24);
        sizes[3] = version ? le32(image + 1632) : 0;
        tree_n = version == 2 ? le32(image + 1648) : 0;
        *why = "the boot image is truncated";
        for (k = 0, from = page; k < 4; k++) {
            if (from > n || sizes[k] > n - from)
                return 0;
            part[k] = image + from;
            from += ((size_t)sizes[k] + page - 1) & ~(size_t)(page - 1);
        }
        if (tree_n && (from > n || tree_n > n - from))
            return 0;
        tree = image + from;
        kernel = part[0], kernel_n = sizes[0], ramdisk = part[1], ramdisk_n = sizes[1];
    }
    *why = "larger than the 8 MiB that start from RAM";
    if (kernel_n > max || ramdisk_n > max || tree_n > max)
        return 0;
    if (kernel_n >= TRAMPOLINE && is_zimage(kernel + TRAMPOLINE, kernel_n - TRAMPOLINE)) {
        *why = "a finished payload takes no initramfs or device tree of its own";
        if (ramdisk_n || tree_n)
            return 0;
        memcpy(out, kernel, kernel_n);
        return kernel_n;
    }
    *why = "not a payload.bin or an ARM zImage";
    if (!is_zimage(kernel, kernel_n))
        return 0;
    if (!tree_n) {
        size_t end = le32(kernel + 0x2c) - le32(kernel + 0x28);
        *why = "no device tree: append it to the zImage, or give it with --dtb";
        if (end < 0x30 || end > kernel_n || kernel_n - end < 8 || be32(kernel + end) != 0xd00dfeed)
            return 0;
        tree = kernel + end, tree_n = kernel_n - end, kernel_n = end;
    }
    at = TRAMPOLINE + kernel_n + tree_n;
    *why = "larger than the 8 MiB that start from RAM";
    if (at > max || (ramdisk_n && ((at + 4095) & ~(size_t)4095) + ramdisk_n > max))
        return 0;
    memcpy(out, trampoline, TRAMPOLINE);
    memcpy(out + TRAMPOLINE, kernel, kernel_n);
    memcpy(out + TRAMPOLINE + kernel_n, tree, tree_n);
    if (ramdisk_n) {
        size_t whole = (at + 4095) & ~(size_t)4095;
        *why = "an initramfs needs the device tree's /chosen linux,initrd-start and -end (placeholders)";
        if (!set_initrd(out + TRAMPOLINE + kernel_n, tree_n, INITRD_PHYS, INITRD_PHYS + (unsigned)ramdisk_n))
            return 0;
        memset(out + at, 0, whole - at);
        memcpy(out + IRD1, "IRD1", 4);
        put_le32(out + IRD1 + 4, (unsigned)whole);
        put_le32(out + IRD1 + 8, (unsigned)ramdisk_n);
        put_le32(out + IRD1 + 12, 0);
        memcpy(out + whole, ramdisk, ramdisk_n);
        at = whole + ramdisk_n;
    }
    return at;
}

/* ---- the protocol -------------------------------------------------------------------- */

static const struct fastboot_ops *ops;
static struct fastboot_partition list[FASTBOOT_PARTITIONS];
static unsigned listed;
static const unsigned char *data; /* the download */
static size_t data_n;

/* KIND (OKAY, FAIL, INFO, DATA) and TEXT; -1 when the computer is gone */
static int reply(const char *kind, const char *text)
{
    char line[4 + FASTBOOT_TEXT];
    size_t n = length_of(text);
    if (n > FASTBOOT_TEXT)
        n = FASTBOOT_TEXT;
    memcpy(line, kind, 4);
    memcpy(line + 4, text, n);
    return ops->write(line, n + 4);
}

/* each line of TEXT but the last as INFO, the last as KIND's text */
static int reply_lines(const char *kind, char *text)
{
    char *start = text;
    size_t n = length_of(text);
    while (n && (text[n - 1] == '\n' || text[n - 1] == '\r'))
        text[--n] = 0;
    for (char *p = text; *p; p++)
        if (*p == '\n') {
            *p = 0;
            if (reply("INFO", start))
                return -1;
            start = p + 1;
        } else if (*p == '\t') {
            *p = ' ';
        }
    return reply(kind, start);
}

/* a hexadecimal number ended by END, past which *P moves; 0 when it is not one */
static int hexadecimal(const char **p, char end, unsigned long long *v)
{
    unsigned digits = 0;
    const char *s = *p;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        s += 2;
    for (*v = 0; *s && *s != end; s++, digits++) {
        unsigned d = *s >= '0' && *s <= '9' ? (unsigned)(*s - '0') : (unsigned)((*s | 32) - 'a' + 10);
        if (d > 15 || digits == 15)
            return 0;
        *v = *v << 4 | d;
    }
    *p = *s ? s + 1 : s;
    return digits && *s == end;
}

static const struct fastboot_partition *partition(const char *name)
{
    if (!listed)
        listed = ops->partitions(list);
    const struct fastboot_partition *found = 0;
    unsigned close = 0;
    for (unsigned i = 0; i < listed; i++) {
        int match = name_match(name, list[i].name);
        if (match == 2)
            return &list[i];
        if (match)
            found = &list[i], close++;
    }
    return close == 1 ? found : 0;
}

static int partition_var(const struct fastboot_partition *q, unsigned what, char *out, size_t size)
{
    if (what == 0)
        return snprintf(out, size, "0x%llx", q->bytes);
    return snprintf(out, size, "%s", what == 1 ? q->type : what == 2 ? (q->writable ? "yes" : "no") : "no");
}

static const char *const of_partition[] = {"partition-size", "partition-type", "partition-writable", "has-slot",
                                           "is-logical"};

static int getvar(const char *name)
{
    char value[FASTBOOT_TEXT + 1], line[2 * FASTBOOT_TEXT];
    if (!strcmp(name, "all")) {
        for (const char *const *v = ops->vars; *v; v++)
            if (ops->var(*v, value, sizeof(value))) {
                snprintf(line, sizeof(line), "%s:%s", *v, value);
                if (reply("INFO", line))
                    return -1;
            }
        listed = ops->partitions(list);
        for (unsigned i = 0; i < listed; i++)
            for (unsigned k = 0; k < 4; k++) {
                partition_var(&list[i], k, value, sizeof(value));
                snprintf(line, sizeof(line), "%s:%s:%s", of_partition[k], list[i].name, value);
                if (reply("INFO", line))
                    return -1;
            }
        return reply("OKAY", "");
    }
    for (unsigned k = 0; k < sizeof(of_partition) / sizeof(of_partition[0]); k++) {
        const char *of = after(name, of_partition[k]);
        if (of && *of == ':') {
            const struct fastboot_partition *q = partition(of + 1);
            if (!q)
                return reply("FAIL", "no such partition; see: fastboot getvar all");
            partition_var(q, k, value, sizeof(value));
            return reply("OKAY", value);
        }
    }
    return ops->var(name, value, sizeof(value)) ? reply("OKAY", value) : reply("FAIL", "no such variable");
}

static int download(const char *size)
{
    unsigned long long n;
    char line[64];
    unsigned char *p;
    size_t got = 0, said = 0;
    data = 0, data_n = 0;
    if (!hexadecimal(&size, 0, &n) || !n)
        return reply("FAIL", "download:SIZE, in hexadecimal");
    if (n > FASTBOOT_DOWNLOAD_MAX)
        return reply("FAIL", "larger than max-download-size");
    p = ops->buffer((size_t)n);
    if (!p)
        return reply("FAIL", "the iPad has not enough free memory");
    snprintf(line, sizeof(line), "%08x", (unsigned)n);
    if (reply("DATA", line))
        return -1;
    while (got < n) {
        long r;
        if (got >= said) {
            snprintf(line, sizeof(line), "Receiving: %u of %u MB", (unsigned)(got >> 20),
                     (unsigned)((n + (1 << 20) - 1) >> 20));
            ops->busy(line);
            said = got + (4u << 20);
        }
        r = ops->read(p + got, (size_t)n - got);
        if (r < 0)
            return -1;
        got += (size_t)r;
    }
    data = p, data_n = got;
    return reply("OKAY", "");
}

/* runs ARGS and answers with its last line, the others as INFO */
static int command(const char *const args[], const void *in, size_t n)
{
    static char text[4096];
    int code = ops->run(args, in, n, text, sizeof(text));
    if (code && !text[0])
        snprintf(text, sizeof(text), "%s: exit status %d", args[1], code);
    return reply_lines(code ? "FAIL" : "OKAY", text);
}

/* 1 when Linux starts */
static int boot(void)
{
    const char *why = "nothing was downloaded", *path;
    const unsigned char *trampoline = ops->trampoline();
    size_t n = data_n, made;
    unsigned char *room;
    static char text[4096];
    if (!n)
        return reply("FAIL", why);
    if (!trampoline)
        return reply("FAIL", "the trampoline is missing on the iPad");
    /* the payload is made behind the download, in the same buffer */
    if (n > FASTBOOT_DOWNLOAD_MAX - (8u << 20))
        return reply("FAIL", "larger than the 8 MiB that start from RAM");
    room = ops->buffer(n + (8u << 20));
    if (!room)
        return reply("FAIL", "the iPad has not enough free memory");
    made = fastboot_payload(room, n, trampoline, room + n, 8u << 20, &why);
    data_n = 0;
    if (!made)
        return reply("FAIL", why);
    path = ops->store(room + n, made);
    if (!path)
        return reply("FAIL", "the payload could not be stored on the iPad");
    ops->busy("Starting a kernel from RAM");
    const char *const args[] = {"ipad-boot", "ram", path, 0};
    int code = ops->run(args, 0, 0, text, sizeof(text));
    if (reply_lines(code ? "FAIL" : "OKAY", text))
        return -1;
    return !code;
}

static int fetch(const char *rest)
{
    char name[40], offset[24], bytes[24], line[80];
    unsigned k = 0;
    unsigned long long at = 0, n = 0;
    const struct fastboot_partition *q;
    while (*rest && *rest != ':' && k < sizeof(name) - 1)
        name[k++] = *rest++;
    name[k] = 0;
    q = partition(name);
    if (!q)
        return reply("FAIL", "no such partition; see: fastboot getvar all");
    if (*rest == ':') {
        rest++;
        if (!hexadecimal(&rest, ':', &at) || !hexadecimal(&rest, 0, &n))
            return reply("FAIL", "fetch:NAME:OFFSET:SIZE, in hexadecimal");
    } else {
        n = q->bytes;
    }
    if ((at | n) & 4095 || !n || n > FASTBOOT_FETCH_MAX || at > q->bytes || n > q->bytes - at)
        return reply("FAIL", "whole 4096-byte blocks of the partition, at most max-fetch-size");
    snprintf(line, sizeof(line), "Reading %s: %u of %u MB", q->name, (unsigned)(at >> 20), (unsigned)(q->bytes >> 20));
    ops->busy(line);
    snprintf(offset, sizeof(offset), "%llu", at);
    snprintf(bytes, sizeof(bytes), "%llu", n);
    snprintf(line, sizeof(line), "%08x", (unsigned)n);
    if (reply("DATA", line))
        return -1;
    const char *const args[] = {"ipad-boot", "dump", q->name, offset, bytes, 0};
    int code = ops->run(args, 0, 0, 0, (size_t)n);
    if (code < 0)
        return -1;
    return code ? reply("FAIL", "the partition did not read completely") : reply("OKAY", "");
}

/* "flash" of the download into, or "erase" of, the partition NAME */
static int change(const char *verb, const char *name)
{
    char line[160];
    const struct fastboot_partition *q = partition(name);
    int flash = verb[0] == 'f';
    if (!q)
        return reply("FAIL", "no such partition; see: fastboot getvar all");
    const char *const args[] = {"ipad-boot", verb, q->name, 0};
    if (!q->writable)
        return reply("FAIL", "iOS's own partition: never written");
    if (flash && !data_n)
        return reply("FAIL", "nothing was downloaded");
    if (flash) {
        /* each piece of a sparse image has the whole image's size, in blocks */
        int sparse = data_n >= 28 && le32(data) == 0xed26ff3a;
        unsigned long long n = sparse ? (unsigned long long)le32(data + 16) * le32(data + 12) : data_n;
        if (n > q->bytes) {
            snprintf(line, sizeof(line), "%s holds %llu MB, the image is %llu MB: nothing was written", q->name,
                     q->bytes >> 20, (n + (1 << 20) - 1) >> 20);
            return reply("FAIL", line);
        }
    }
    snprintf(line, sizeof(line), "%s %s", flash ? "Writing" : "Erasing", q->name);
    ops->busy(line);
    int r = command(args, flash ? data : 0, flash ? data_n : 0);
    data_n = 0;
    listed = 0; /* its contents changed */
    return r;
}

static const struct {
    const char *name, *args[4], *help;
} oem[] = {
    {"help", {0}, ""},
    {"partitions", {"ipad-boot", "partitions", 0}, "every partition: number, name, bytes, contents, access"},
    {"systems", {"ipad-boot", "systems", 0}, "the Linux systems and whether each can start"},
    {"status", {"ipad-boot", "status", 0}, "the bootloader's configuration, state and log"},
    {"shell", {"ipad-boot", "shell", 0}, "end fastboot mode: iOS stays up with SSH"},
    {"reset", {"ipad-boot", "reset", 0}, "forget the failed starts"},
    {"poweroff", {"ipad-boot", "reboot", "poweroff", 0}, "power off"},
};

static int oem_command(const char *name)
{
    char line[160];
    const char *system = after(name, "boot ");
    if (system) {
        const char *const args[] = {"ipad-boot", "boot", system, 0};
        snprintf(line, sizeof(line), "Starting %s", system);
        ops->busy(line);
        return command(args, 0, 0);
    }
    for (unsigned i = 1; i < sizeof(oem) / sizeof(oem[0]); i++)
        if (!strcmp(name, oem[i].name))
            return command(oem[i].args, 0, 0);
    for (unsigned i = 1; i < sizeof(oem) / sizeof(oem[0]); i++) {
        snprintf(line, sizeof(line), "oem %s: %s", oem[i].name, oem[i].help);
        if (reply("INFO", line))
            return -1;
    }
    if (reply("INFO", "oem boot SYSTEM: start an installed system, by its partition's name or number"))
        return -1;
    return !strcmp(name, "help") ? reply("OKAY", "") : reply("FAIL", "no such oem command");
}

int fastboot_serve(const struct fastboot_ops *given)
{
    char line[512];
    ops = given;
    for (;;) {
        const char *rest;
        int r;
        long n;
        ops->busy(0);
        n = ops->read(line, sizeof(line) - 1);
        if (n < 0)
            return 0;
        if (!n)
            continue;
        line[n] = 0;
        if ((rest = after(line, "getvar:"))) {
            r = getvar(rest);
        } else if ((rest = after(line, "download:"))) {
            r = download(rest);
        } else if (!strcmp(line, "boot")) {
            r = boot();
            if (r == 1)
                return 1;
        } else if ((rest = after(line, "fetch:"))) {
            r = fetch(rest);
        } else if ((rest = after(line, "flash:"))) {
            r = change("flash", rest);
        } else if ((rest = after(line, "erase:"))) {
            r = change("erase", rest);
        } else if (!strcmp(line, "reboot") || !strcmp(line, "reboot-bootloader") || !strcmp(line, "reboot-fastboot")) {
            const char *const args[] = {"ipad-boot", "reboot", line[6] ? "bootloader" : 0, 0};
            ops->busy("Restarting");
            r = command(args, 0, 0);
        } else if (!strcmp(line, "continue")) {
            const char *const args[] = {"ipad-boot", "boot", 0};
            ops->busy("Starting Linux");
            r = command(args, 0, 0);
        } else if ((rest = after(line, "oem "))) {
            r = oem_command(rest);
        } else {
            r = reply("FAIL", "unknown command");
        }
        if (r < 0)
            return 0;
    }
}
