/* SPDX-License-Identifier: GPL-2.0-only */
/* ext4-cat IMAGE PATH: ios/launcher/ext4.c on the host, PATH's contents to stdout;
 * ext4-cat IMAGE --label: its volume label, or "not ext" */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>	/* malloc, free for ext4.c */
#include <unistd.h>

static int dev = -1;

static int ext4_dev_read(unsigned long long off, void *buf, unsigned long len)
{
	if (off % 4096 || len % 4096)
		return -1;		/* the raw device's rule */
	return pread(dev, buf, len, (off_t)off) == (ssize_t)len ? 0 : -1;
}

#include "../ext4.c"

int main(int argc, char **argv)
{
	static struct ext4 fs;
	unsigned long long len;
	unsigned char *p;
	const char *why;
	unsigned int ino;
	if (argc != 3 || (dev = open(argv[1], O_RDONLY)) < 0)
		return 2;
	why = ext4_open(&fs);
	if (!strcmp(argv[2], "--label")) {	/* the label, or why there is no ext at all */
		printf("%s\n", fs.ext ? fs.label : "not ext");
		return 0;
	}
	if (why) {
		fprintf(stderr, "ext4-cat: %s\n", why);
		return 1;
	}
	ino = ext4_lookup(&fs, argv[2]);
	p = ino ? ext4_file(&fs, ino, 0x8000, 64ull << 20, &len) : 0;
	if (!p) {
		fprintf(stderr, "ext4-cat: %s: not found or not readable\n", argv[2]);
		return 1;
	}
	fwrite(p, 1, len, stdout);
	return 0;
}
