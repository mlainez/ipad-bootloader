/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * ipad-bootloader-helper, run as root by ipad-boot (the bootloader daemon):
 *
 *   ipad-bootloader-helper systems      the Linux systems on the flash: one line per
 *                                       partition holding an ext2/3/4 file system,
 *                                       "system N STATUS PARTITION LABEL DETAIL"
 *                                       (tab-separated; STATUS ok, empty, bad or
 *                                       unreadable; N is the partition's number)
 *   ipad-bootloader-helper check [N]    the device, its flash, the boot files and
 *                                       the payload of system N
 *   ipad-bootloader-helper boot [N]     check, then start system N (detached)
 *   ipad-bootloader-helper flash        the flash as iOS reports it, and whether it
 *                                       is supported
 *   ipad-bootloader-helper request [N]  the one-shot request system N left for the
 *                                       bootloader: the first line of /boot/next in
 *                                       its ext4 ("bootloader TOKEN" or "poweroff
 *                                       TOKEN"); nothing when there is none. iOS
 *                                       cannot write the ext4, so the bootloader
 *                                       remembers the TOKEN.
 *   ipad-bootloader-helper ram FILE     start the payload FILE (an iOS path) once, from RAM:
 *                                       no partition is needed, read or changed
 *   ipad-bootloader-helper partitions   every partition: "partition N NAME BYTES"
 *                                       (tab-separated)
 *   ipad-bootloader-helper dump PARTITION [OFFSET BYTES]
 *                                       a partition (its number or name), or whole 4096-byte
 *                                       blocks of it, to standard output; errors go to
 *                                       standard error
 *
 * Without N: the partition named Linux when it holds a system to start, else the
 * first partition that does.
 *
 * Linux writes the flash, so nothing goes on unless the flash is the supported one
 * (devices/<device>/flash_profile.h): on any other the helper stops with status 77
 * before anything reads the flash or Linux starts.
 *
 * Only these commands, only on the device and iOS build of device.h, and only with
 * the boot files whose SHA-256 was compiled in (assets.h: Apple's patched loaders,
 * the loader and its stub). boot runs the loader (LOADER_ARGS), which keeps running
 * until Linux starts; its output goes to the log.
 *
 * The kernel a system boots is /boot/payload.bin in its ext4 (read by
 * ios/launcher/ext4.c from the partition's raw device, found in the partition table
 * iOS presents on /dev/rdisk0s1), so Linux updates its own kernel. It is the user's
 * build, checked for its form (payload_ok), not against a digest. Without one, or
 * with an ext4 whose journal needs recovery, check and boot fail with status 78 and
 * Linux does not start.
 *
 * Every line it says also goes to iOS's system log (syslog, facility daemon).
 */
#include "device.h"
#include "flash_check.h"
#include "flash_profile.h"
#include "gpt_plan.h"
#include "ioreg_text.h"

typedef __SIZE_TYPE__ size_t;
extern int open(const char *, int, ...);
extern long read(int, void *, unsigned long);
extern int close(int);
extern int strcmp(const char *, const char *);
extern int memcmp(const void *, const void *, size_t);
extern unsigned char *CC_SHA256(const void *, unsigned int, unsigned char *);
extern int sysctlbyname(const char *, void *, size_t *, void *, size_t);
extern int setgid(unsigned int);
extern int setuid(unsigned int);
extern int getuid(void);
extern int fork(void);
extern int setsid(void);
extern int dup2(int, int);
extern void (*signal(int, void (*)(int)))(int);
extern void sync(void);
extern int execve(const char *, char *const[], char *const[]);
extern int snprintf(char *, size_t, const char *, ...);
extern void _exit(int) __attribute__((noreturn));
extern void *malloc(size_t);
extern void free(void *);
extern long write(int, const void *, unsigned long);
extern long long lseek(int, long long, int);
extern int waitpid(int, int *, int);
extern unsigned int sleep(unsigned int);
extern void openlog(const char *, int, int);
extern void syslog(int, const char *, ...);

#define LOG_PID 0x01
#define LOG_DAEMON (3 << 3)
#define LOG_NOTICE 5

static unsigned long length(const char *s)
{
	unsigned long n = 0;
	while (s[n])
		n++;
	return n;
}

/* a line to standard output (the log, or ipad-boot), unbuffered: a stdio buffer would go
 * with the exec; and to the system log */
static void say(const char *s)
{
	write(1, s, length(s));
	write(1, "\n", 1);
	syslog(LOG_NOTICE, "%s", s);
}

static int dev = -1;

static int ext4_dev_read(unsigned long long off, void *buf, unsigned long len)
{
	unsigned long n = 0;
	long r;
	if (lseek(dev, (long long)off, 0) != (long long)off)
		return -1;
	while (n < len && (r = read(dev, (char *)buf + n, len - n)) > 0)
		n += (unsigned long)r;
	return n == len ? 0 : -1;
}

#include "ext4.c"

struct asset {
	const char *path;
	size_t length;
	unsigned char digest[32];
};
#include "assets.h"

#define LOG "/var/log/ipad-bootloader-helper.log"
#define DISK "/dev/rdisk0s1"
#define EXT4_PAYLOAD "/var/run/ipad-bootloader-payload.bin"

/* A payload: a 4 KiB trampoline, then a zImage (its magic at 0x24) */
static int payload_ok(const unsigned char *p, unsigned long long len)
{
	return len >= 0x1030 && len <= PAYLOAD_MAX && e4_le32(p + 0x1024) == 0x016f2818;
}

static struct gpt_table table;

/* the partition table iOS presents; the number of partitions, 0 when it does not read */
static unsigned partitions(void)
{
	static unsigned char header[GPT_SECTOR], entries[GPT_SECTOR];
	int fd = open(DISK, 0), ok;
	ok = fd >= 0 && lseek(fd, GPT_PRIMARY_HEADER * GPT_SECTOR, 0) == (long long)(GPT_PRIMARY_HEADER * GPT_SECTOR) &&
	     read(fd, header, GPT_SECTOR) == GPT_SECTOR && read(fd, entries, GPT_SECTOR) == GPT_SECTOR;
	if (fd >= 0)
		close(fd);
	return ok ? gpt_names(header, entries, &table) : 0;
}

/* a payload into EXT4_PAYLOAD, where the loader reads it; 0 when it is written */
static int stage(const unsigned char *p, unsigned long len)
{
	int out = open(EXT4_PAYLOAD, 0x0001 | 0x0200 | 0x0400, 0600);	/* O_WRONLY|O_CREAT|O_TRUNC */
	int ok = out >= 0 && write(out, p, len) == (long)len;
	if (out >= 0)
		close(out);
	return ok ? 0 : -1;
}

enum status { NOT_EXT, OK, EMPTY, BAD, UNREADABLE };
static const char *const status_name[] = {"other", "ok", "empty", "bad", "unreadable"};

/* What partition N (from 1) holds, with why when it is not a system to start; with STAGING,
 * an OK payload is also copied to EXT4_PAYLOAD (BAD when that fails). */
static enum status probe(unsigned n, int staging, struct ext4 *fs, const char **why)
{
	char path[32];
	unsigned long long len = 0;
	unsigned char *p = 0;
	unsigned int ino;
	enum status st;
	snprintf(path, sizeof(path), DISK "s%u", n);
	*why = 0;
	fs->ext = 0;
	fs->label[0] = 0;
	dev = open(path, 0);
	if (dev < 0) {
		*why = "the partition does not open";
		return NOT_EXT;
	}
	*why = ext4_open(fs);
	if (*why) {
		close(dev);
		return fs->ext ? UNREADABLE : NOT_EXT;
	}
	ino = ext4_lookup(fs, "/boot/payload.bin");
	p = ino ? ext4_file(fs, ino, 0x8000, PAYLOAD_MAX, &len) : 0;
	close(dev);
	if (!ino) {
		*why = "no /boot/payload.bin";
		st = EMPTY;
	} else if (!p) {
		*why = "/boot/payload.bin does not read, or is larger than the payload limit";
		st = BAD;
	} else if (!payload_ok(p, len)) {
		*why = "/boot/payload.bin is not a payload (trampoline and zImage)";
		st = BAD;
	} else {
		*why = "/boot/payload.bin";
		st = OK;
	}
	if (st == OK && staging && stage(p, (unsigned long)len))
		*why = "could not write " EXT4_PAYLOAD, st = BAD;
	free(p);
	return st;
}

/* "system N STATUS PARTITION LABEL DETAIL" for each partition after Data (STATUS "other"
 * when it holds no ext file system: another launcher's, say); the number that can start */
static int systems(void)
{
	static struct ext4 fs;
	char line[256];
	const char *why;
	int ok = 0;
	unsigned count = partitions();
	if (!count)
		say("the partition table does not read");
	for (unsigned i = 0; i < count; i++) {
		enum status st = probe(i + 1, 0, &fs, &why);
		if (st == NOT_EXT && i < 2)
			continue;
		if (st == NOT_EXT && !why)
			why = "no ext file system";
		ok += st == OK;
		snprintf(line, sizeof(line), "system\t%u\t%s\t%s\t%s\t%s", i + 1, status_name[st], table.entry[i].name,
			 fs.label, why ? why : "");
		write(1, line, length(line));
		write(1, "\n", 1);
		syslog(LOG_NOTICE, "%s", line);
	}
	return ok;
}

/* the system to use: ARG (a partition number), else the partition named Linux when it can
 * start, else the first that can; 0 when there is none, said */
static unsigned choose(const char *arg)
{
	static struct ext4 fs;
	char line[256];
	const char *why;
	unsigned n = 0, count = partitions();
	if (arg) {
		for (const char *c = arg; *c; c++) {
			if (*c < '0' || *c > '9' || n > 99) {
				say("a system is named by its partition number");
				return 0;
			}
			n = n * 10 + (unsigned)(*c - '0');
		}
		if (!n || n > count) {
			say("there is no such partition");
			return 0;
		}
		return n;
	}
	for (unsigned i = 0; i < count; i++)
		if (!strcmp(table.entry[i].name, "Linux") && probe(i + 1, 0, &fs, &why) == OK)
			return i + 1;
	for (unsigned i = 0; i < count; i++)
		if (probe(i + 1, 0, &fs, &why) == OK)
			return i + 1;
	say("no Linux system to start: no partition holds an ext4 with /boot/payload.bin");
	for (unsigned i = 0; i < count; i++) {
		enum status st = probe(i + 1, 0, &fs, &why);
		if (st == NOT_EXT)
			continue;
		snprintf(line, sizeof(line), "%s (partition %u): %s", table.entry[i].name, i + 1, why);
		say(line);
	}
	return 0;
}

/* system N's payload into EXT4_PAYLOAD: 0 when it is there and looks like a payload */
static int stage_payload(unsigned n)
{
	static struct ext4 fs;
	char line[256];
	const char *why;
	enum status st = probe(n, 1, &fs, &why);
	snprintf(line, sizeof(line), "%s (partition %u%s%s): %s%s", table.entry[n - 1].name, n, fs.label[0] ? ", " : "",
		 fs.label, st == OK ? "staged " : "no Linux system to start: ", why ? why : "no ext4");
	say(line);
	return st == OK ? 0 : -1;
}

/* the first line of /boot/next in system N's ext4, said; nothing when the partition, the
 * ext4 or the file is missing */
static void ext4_request(unsigned n)
{
	static struct ext4 fs;
	unsigned long long len = 0;
	unsigned char *p = 0;
	unsigned int ino;
	char path[32], line[128];
	unsigned long k = 0;
	snprintf(path, sizeof(path), DISK "s%u", n);
	dev = open(path, 0);
	if (dev < 0)
		return;
	if (!ext4_open(&fs)) {
		ino = ext4_lookup(&fs, "/boot/next");
		p = ino ? ext4_file(&fs, ino, 0x8000, 4096, &len) : 0;
	}
	close(dev);
	while (p && k < len && k < sizeof(line) - 1 && p[k] != '\n' && p[k] != '\r') {
		line[k] = (char)p[k];
		k++;
	}
	line[k] = 0;
	free(p);
	if (k)
		say(line);
}

/* the payload in the file PATH, staged: 0 when it looks like a payload */
static int stage_file(const char *path)
{
	unsigned char *p = malloc(PAYLOAD_MAX + 1);
	unsigned long n = 0;
	long r = -1;
	int fd = open(path, 0), st = -1;
	while (fd >= 0 && p && n <= PAYLOAD_MAX && (r = read(fd, p + n, PAYLOAD_MAX + 1 - n)) > 0)
		n += (unsigned long)r;
	if (fd >= 0)
		close(fd);
	if (fd < 0 || !p || r < 0)
		say("the payload file does not read");
	else if (n > PAYLOAD_MAX)
		say("the payload is larger than 8 MiB");
	else if (!payload_ok(p, n))
		say("the file is not a payload (trampoline and zImage; scripts/make-payload makes one)");
	else if (stage(p, n))
		say("could not write " EXT4_PAYLOAD);
	else
		st = 0;
	free(p);
	return st;
}

/* a decimal number up to 2^48; -1 when S is anything else */
static long long number(const char *s)
{
	long long v = 0;
	if (!*s)
		return -1;
	for (; *s; s++) {
		if (*s < '0' || *s > '9' || v >> 48)
			return -1;
		v = v * 10 + (*s - '0');
	}
	return v;
}

static void complain(const char *s)
{
	write(2, s, length(s));
	write(2, "\n", 1);
}

static long long partition_bytes(unsigned i)
{
	return (long long)(table.entry[i].last - table.entry[i].first + 1) * GPT_SECTOR;
}

static int list_partitions(void)
{
	char line[128];
	unsigned count = partitions();
	for (unsigned i = 0; i < count; i++) {
		snprintf(line, sizeof(line), "partition\t%u\t%s\t%lld\n", i + 1, table.entry[i].name, partition_bytes(i));
		write(1, line, length(line));
	}
	if (!count)
		complain("the partition table does not read");
	return count ? 0 : 78;
}

/* BYTES from OFFSET of the partition NAME (or its number) to standard output */
static int dump(const char *name, const char *offset, const char *bytes)
{
	enum { PIECE = 1 << 20 };
	char path[32];
	unsigned i, count = partitions();
	long long n = number(name), at = offset ? number(offset) : 0, left;
	unsigned char *p = malloc(PIECE);
	int fd;
	for (i = 0; i < count; i++)
		if (n == (long long)i + 1 || !strcmp(table.entry[i].name, name))
			break;
	if (i == count || !p) {
		complain("there is no such partition");
		return 78;
	}
	left = bytes ? number(bytes) : partition_bytes(i);
	if (at < 0 || left <= 0 || (at | left) & (GPT_SECTOR - 1) || at + left > partition_bytes(i)) {
		complain("OFFSET and BYTES must be whole 4096-byte blocks inside the partition");
		return 64;
	}
	snprintf(path, sizeof(path), DISK "s%u", i + 1);
	fd = open(path, 0);
	if (fd < 0 || lseek(fd, at, 0) != at) {
		complain("the partition does not open");
		return 78;
	}
	while (left > 0) {
		long want = left < PIECE ? (long)left : PIECE, got = read(fd, p, (unsigned long)want), done = 0;
		if (got <= 0) {
			complain("the partition does not read to its end");
			return 74;
		}
		while (done < got) {
			long w = write(1, p + done, (unsigned long)(got - done));
			if (w <= 0)
				return 74;
			done += w;
		}
		left -= got;
	}
	close(fd);
	free(p);
	return 0;
}

static int verify(void)
{
	char model[32] = {0}, build[32] = {0};
	size_t ml = sizeof(model), bl = sizeof(build);
	if (sysctlbyname("hw.machine", model, &ml, 0, 0) ||
	    sysctlbyname("kern.osversion", build, &bl, 0, 0))
		return 1;
	if (strcmp(model, DEVICE_NAME) || strcmp(build, DEVICE_BUILD))
		return 2;
	for (size_t i = 0; i < sizeof(assets) / sizeof(assets[0]); i++) {
		const struct asset *a = &assets[i];
		unsigned char digest[32], *p = malloc(a->length + 1);
		size_t n = 0;
		long r;
		int fd = open(a->path, 0);
		if (fd < 0 || !p) {
			if (fd >= 0)
				close(fd);
			free(p);
			return 3;
		}
		while (n <= a->length && (r = read(fd, p + n, a->length + 1 - n)) > 0)
			n += (size_t)r;
		close(fd);
		CC_SHA256(p, (unsigned int)n, digest);
		free(p);
		if (n != a->length || memcmp(digest, a->digest, 32))
			return 4;
	}
	return 0;
}

static char flash_text[FLASH_TEXT_MAX];

/* 1 when iOS reports the supported flash; else 0, with the reason said */
static int flash_supported(void)
{
	char why[256];
	if (ioreg_text("IOFlashStorageDevice", flash_text, sizeof(flash_text))) {
		say("iOS does not describe its flash (no IOFlashStorageDevice); nothing was done.");
		return 0;
	}
	if (flash_check(flash_text, FLASH_PROFILE, why, sizeof(why))) {
		say("This iPad's flash is not the supported one; nothing was done.");
		say(why);
		return 0;
	}
	return 1;
}

int main(int argc, char **argv)
{
	int err, child, log, input;
	unsigned n;
	const char *cmd = argc >= 2 ? argv[1] : "";
	int takes_n = !strcmp(cmd, "check") || !strcmp(cmd, "boot") || !strcmp(cmd, "request");
	int ram = !strcmp(cmd, "ram"), dumps = !strcmp(cmd, "dump"), lists = !strcmp(cmd, "partitions");
	if (!(argc == 2 && (takes_n || lists || !strcmp(cmd, "flash") || !strcmp(cmd, "systems"))) &&
	    !(argc == 3 && (takes_n || ram || dumps)) && !(argc == 5 && dumps))
		return 64;
	openlog("ipad-bootloader-helper", LOG_PID, LOG_DAEMON);
	if (!strcmp(cmd, "flash")) {
		int ok = flash_supported();
		write(1, flash_text, length(flash_text));
		if (ok)
			say("Supported.");
		return ok ? 0 : 77;
	}
	if (setgid(0) || setuid(0) || getuid() != 0)
		return 65;
	err = verify();
	if (err) {
		say("The boot files or the device identity failed verification.");
		return 70 + err;
	}
	if (lists)
		return list_partitions();
	if (dumps)
		return dump(argv[2], argc == 5 ? argv[3] : 0, argc == 5 ? argv[4] : 0);
	if (!flash_supported())
		return 77;
	if (!strcmp(cmd, "systems"))
		return systems() ? 0 : 78;
	n = ram ? 0 : choose(argc == 3 ? argv[2] : 0);
	if (!strcmp(cmd, "request")) {
		if (n)
			ext4_request(n);
		return 0;
	}
	/* the payload, read into EXT4_PAYLOAD before anything detaches: without one, Linux does
	 * not start and the caller hears it */
	if (ram ? stage_file(argv[2]) : !n || stage_payload(n))
		return 78;
	if (!strcmp(cmd, "check")) {
		say("Boot files, device and Linux payload verified.");
		return 0;
	}
	child = fork();
	if (child < 0)
		return 66;
	if (child > 0)
		return 0;
	if (setsid() < 0)
		_exit(67);
	signal(1, (void (*)(int))1);			/* SIGHUP: ignore */
	signal(13, (void (*)(int))1);			/* SIGPIPE: ignore */
	log = open(LOG, 0x0001 | 0x0008 | 0x0200, 0600);	/* O_WRONLY|O_APPEND|O_CREAT */
	input = open("/dev/null", 0);
	if (log < 0 || input < 0)
		_exit(68);
	dup2(input, 0);
	dup2(log, 1);
	dup2(log, 2);
	if (input > 2)
		close(input);
	if (log > 2)
		close(log);
	sync();
	{
		char *args[] = LOADER_ARGS(EXT4_PAYLOAD);
		char *env[] = {"PATH=/usr/bin:/bin:/usr/sbin:/sbin", 0};
		char line[64];
		/* the loader keeps running until Linux starts; it returns only when it could not
		 * prepare (a busy iOS just after its boot finds no free 64 KiB block): then again,
		 * soon at first */
		static const unsigned char pause[] = {2, 3, 5, 10, 20, 20, 20};
		for (unsigned try = 0; try <= sizeof(pause); try++) {
			int st = 0, pid = fork();
			if (pid == 0) {
				execve(args[0], args, env);
				_exit(127);
			}
			if (pid < 0 || waitpid(pid, &st, 0) != pid)
				break;
			if (try == sizeof(pause)) {
				say(LOADER_NAME " returned: giving up");
				break;
			}
			snprintf(line, sizeof(line), LOADER_NAME " returned: again in %u s", (unsigned)pause[try]);
			say(line);
			sleep(pause[try]);
		}
	}
	_exit(69);
}
