/* SPDX-License-Identifier: GPL-2.0-only */
/* The fastboot protocol, one command after the other, over a transport the caller gives (the
 * USB interface on the iPad, a socket in the host tests). What a command does is the
 * caller's: ipad-boot runs its own command of the same purpose. Nothing here divides. */
#ifndef FASTBOOT_H
#define FASTBOOT_H

typedef __SIZE_TYPE__ size_t;

/* the largest image one "download" takes: fastboot sends a larger one in sparse pieces */
#define FASTBOOT_DOWNLOAD_MAX (32u << 20)
/* the largest piece of a partition one "fetch" gives: fastboot asks for a partition in pieces */
#define FASTBOOT_FETCH_MAX (64u << 20)
/* the longest message of a reply, after its four letters */
#define FASTBOOT_TEXT 250
#define FASTBOOT_PARTITIONS 12

struct fastboot_partition {
    char name[40], type[16];
    unsigned long long bytes;
    int writable; /* a Linux partition: "flash" and "erase" take it */
};

struct fastboot_ops {
    /* one transfer of at most SIZE bytes: its length, or -1 when the computer is gone */
    long (*read)(void *p, size_t size);
    /* all of it: 0, or -1 when the computer is gone */
    int (*write)(const void *p, size_t size);
    /* the download buffer, of at least SIZE bytes (up to FASTBOOT_DOWNLOAD_MAX): the same memory
     * every time, its contents kept; 0: no memory */
    unsigned char *(*buffer)(size_t size);
    /* variable NAME's value into OUT; 0 when there is no such variable */
    int (*var)(const char *name, char *out, size_t size);
    /* the names var() knows, ended by 0 */
    const char *const *vars;
    /* the partitions into LIST (FASTBOOT_PARTITIONS); their number */
    unsigned (*partitions)(struct fastboot_partition *list);
    /* Runs the program ARGS (0-ended). IN, of N bytes, is its standard input when not 0. Its
     * output goes to OUT in lines (cut at SIZE), or, when OUT is 0, exactly SIZE bytes of it
     * to the computer with write(). Its exit status, or -1. */
    int (*run)(const char *const args[], const void *in, size_t n, char *out, size_t size);
    /* a payload for "boot": its file's path, or 0 */
    const char *(*store)(const unsigned char *p, size_t n);
    /* the 4 KiB trampoline a payload starts with, or 0 */
    const unsigned char *(*trampoline)(void);
    /* what goes on, for the screen; a command other than getvar also keeps iOS up */
    void (*busy)(const char *what);
};

/* Commands until the transport ends (0), or "boot" and "continue" started Linux (1). */
int fastboot_serve(const struct fastboot_ops *ops);

/* The payload "boot" starts (docs/IMAGES.md) from what was downloaded: a finished payload, a
 * zImage with its device tree appended, or either in an Android boot image (header 0 to 2)
 * whose RAM disk is the initramfs. Written to OUT, of at most MAX bytes; its length, or 0
 * with why in WHY. */
size_t fastboot_payload(const unsigned char *image, size_t n, const unsigned char trampoline[4096], unsigned char *out,
                        size_t max, const char **why);

#endif
