// SPDX-License-Identifier: GPL-2.0-only
/* The fastboot code of the iPad behind fastboot's TCP transport, for host/tests/test_fastboot.py:
 *     fastboot_tcp DIR
 * prints its port. A partition NAME is the file DIR/NAME; System is iOS's. "flash" goes through
 * the helper's image writer; DIR/commands gets the commands run, DIR/booted the payload. */
#include "fastboot.h"

#include <arpa/inet.h>
#include <endian.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *dir;
static int sock;

static char *in_dir(const char *name)
{
    static char path[2][512];
    static int k;
    k ^= 1;
    snprintf(path[k], sizeof(path[k]), "%s/%s", dir, name);
    return path[k];
}

static int all(void *p, size_t n)
{
    ssize_t r;
    for (; n; n -= (size_t)r, p = (char *)p + r)
        if ((r = recv(sock, p, n, 0)) <= 0)
            return -1;
    return 0;
}

/* a message is its length, 8 bytes big-endian, then the data; read in parts of any size */
static uint64_t left;
static long tcp_read(void *p, size_t n)
{
    if (!left) {
        if (all(&left, 8))
            return left = 0, -1;
        left = be64toh(left);
    }
    if (n > left)
        n = left;
    if (all(p, n))
        return -1;
    left -= n;
    return (long)n;
}

static int tcp_write(const void *p, size_t n)
{
    uint64_t size = htobe64(n);
    return send(sock, &size, 8, MSG_NOSIGNAL) == 8 && send(sock, p, n, MSG_NOSIGNAL) == (ssize_t)n ? 0 : -1;
}

static unsigned char *buffer(size_t n)
{
    static unsigned char *p;
    if (!p)
        p = malloc(FASTBOOT_DOWNLOAD_MAX);
    return n <= FASTBOOT_DOWNLOAD_MAX ? p : 0;
}

static const char *const vars[] = {"product", "max-download-size", "max-fetch-size", 0};
static int var(const char *name, char *out, size_t n)
{
    if (!strcmp(name, "product"))
        return snprintf(out, n, "iPad1,1"), 1;
    if (!strcmp(name, "max-download-size"))
        return snprintf(out, n, "0x%x", FASTBOOT_DOWNLOAD_MAX), 1;
    if (!strcmp(name, "max-fetch-size"))
        return snprintf(out, n, "0x%x", FASTBOOT_FETCH_MAX), 1;
    return 0;
}

static unsigned partitions(struct fastboot_partition *list)
{
    static const char *const names[] = {"System", "Nerves"};
    for (unsigned i = 0; i < 2; i++) {
        struct stat st;
        memset(&list[i], 0, sizeof(list[i]));
        if (stat(in_dir(names[i]), &st))
            return i;
        strcpy(list[i].name, names[i]);
        strcpy(list[i].type, i ? "raw" : "hfs");
        list[i].bytes = (unsigned long long)st.st_size;
        list[i].writable = i == 1;
    }
    return 2;
}

/* the image writer, from memory into a file */
static const unsigned char *image;
static size_t image_n;
static int disk;
static long image_in(void *p, unsigned long n)
{
    if (n > image_n)
        n = image_n;
    memcpy(p, image, n);
    image += n, image_n -= n;
    return (long)n;
}
static int image_out(unsigned long long at, const unsigned char *p, unsigned long n)
{
    if (at % 4096 || n % 4096)
        abort();
    return pwrite(disk, p, n, (off_t)at) == (ssize_t)n ? 0 : -1;
}
#include "../../ios/launcher/image.c"

static int run(const char *const args[], const void *in, size_t n, char *out, size_t size)
{
    FILE *log = fopen(in_dir("commands"), "a");
    for (unsigned i = 0; args[i]; i++)
        fprintf(log, "%s%s", i ? " " : "", args[i]);
    fputc('\n', log);
    fclose(log);
    if (!strcmp(args[1], "dump")) {
        char *p = malloc(size);
        int fd = open(in_dir(args[2]), O_RDONLY);
        int bad = strtoull(args[4], 0, 10) != size || pread(fd, p, size, strtoll(args[3], 0, 10)) != (ssize_t)size ||
                  tcp_write(p, size);
        close(fd);
        free(p);
        return bad;
    }
    if (!strcmp(args[1], "flash") || !strcmp(args[1], "erase")) {
        static unsigned char piece[IMAGE_PIECE], zeros[4];
        unsigned long long done = 0;
        struct stat st;
        const char *why;
        disk = open(in_dir(args[2]), O_RDWR);
        fstat(disk, &st);
        image = in, image_n = n;
        why = args[1][0] == 'f' ? image_write((unsigned long long)st.st_size, piece, &done)
                                : image_fill(0, (unsigned long long)st.st_size, zeros, piece);
        close(disk);
        snprintf(out, size, "%s\n", why ? why : "written");
        return why ? 74 : 0;
    }
    snprintf(out, size, "one\nran %s\n", args[1]);
    return 0;
}

static const char *store(const unsigned char *p, size_t n)
{
    FILE *f = fopen(in_dir("booted"), "wb");
    fwrite(p, 1, n, f);
    fclose(f);
    return "FILE";
}

static const unsigned char *trampoline(void)
{
    static unsigned char page[4096];
    FILE *f = fopen("prebuilt/ipad1_1/trampoline.bin", "rb");
    if (!f || fread(page, 1, 4096, f) != 4096)
        abort();
    fclose(f);
    return page;
}

static void busy(const char *what) { (void)what; }

int main(int argc, char **argv)
{
    static const struct fastboot_ops ops = {tcp_read, tcp_write, buffer,  var,        vars,
                                            partitions, run,     store,   trampoline, busy};
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t n = sizeof(a);
    int s = socket(AF_INET, SOCK_STREAM, 0);
    char hello[4];
    if (argc != 2)
        return 2;
    dir = argv[1];
    if (bind(s, (struct sockaddr *)&a, n) || listen(s, 1) || getsockname(s, (struct sockaddr *)&a, &n))
        return 1;
    printf("%d\n", ntohs(a.sin_port));
    fflush(stdout);
    while ((sock = accept(s, 0, 0)) >= 0) {
        left = 0;
        if (send(sock, "FB01", 4, MSG_NOSIGNAL) == 4 && !all(hello, 4))
            fastboot_serve(&ops);
        close(sock);
    }
    return 0;
}
