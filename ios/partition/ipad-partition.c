// SPDX-License-Identifier: GPL-2.0-only
/* ipad-partition: the partitions for Linux systems on the iPad of device.h, for ./install and
 * ./partition. Nothing is written without --yes; without it, each command says what it
 * would do.
 *
 *   ipad-partition status                     the table, what each partition holds, the
 *                                             free ranges, the Data filesystem, the sizes a
 *                                             new partition may have
 *   ipad-partition add NAME MIB [--yes]       a new partition of MIB MiB: in the first free
 *                                             range that holds it, else taken from the end of
 *                                             Data (Data's HFS volume shrunk first, by Apple's
 *                                             own resize request, mounted)
 *   ipad-partition remove NAME [--keep-free] [--yes]
 *                                             delete partition NAME; when it lies right after
 *                                             Data, Data's partition takes its range (unless
 *                                             --keep-free), and grow-data, after the restart,
 *                                             grows the HFS volume over it
 *   ipad-partition grow-data [--yes]          grow Data's HFS volume to fill its partition
 *
 * Output: "key=value" lines, for the host tools. The table is the GPT iOS's LwVM presents on
 * /dev/rdisk0s1, in 4096-byte sectors; partitions are whole LwVM chunks; Data keeps at least
 * RESERVE_MIB free.
 *
 * Safety, in the order it is checked:
 * - the device and its flash must be the supported ones (device.h, flash_profile.h); on
 *   anything else nothing is opened;
 * - one ipad-partition at a time (an exclusive lock);
 * - one table change per boot: iOS applies a new table at its next start, so after a write
 *   every further change is refused until the iPad has restarted (PENDING holds the boot
 *   time of the write);
 * - System and Data (the first two partitions) are never removed; names are 1 to 36 letters,
 *   digits, '.', '_' or '-';
 * - no table change while the Data filesystem does not fill its partition (grow-data first);
 * - each plan is made by gpt_plan.c and then checked by gpt_plan_check, independently,
 *   against the table read: anything but the intended change refuses the write;
 * - the table is written backup entries, backup header, primary header, primary entries,
 *   each only while all four still hold what the plan was made from, and each is read back.
 *
 * Exit status: 0 done, or nothing to do, or planned; 2 usage; 10 unsupported device or the
 * disk does not open; 11 unexpected disk layout; 12 the request is not possible (size, name,
 * no such partition, protected); 13 the HFS resize failed or the table changed underneath
 * (nothing else was changed); 14 the table update failed part-way; 15 iOS refused the first
 * table write (nothing was changed); 16 unsupported flash (nothing was read); 17 a change is
 * already waiting for a restart, or another ipad-partition is running. */
#include "device.h"
#include "flash_check.h"
#include "flash_profile.h"
#include "gpt_plan.h"
#include "ioreg_text.h"

typedef unsigned long long u64;
extern int open(const char *, int, ...), close(int), fsync(int), ioctl(int, unsigned long, ...);
extern long pread(int, void *, unsigned long, long long), pwrite(int, const void *, unsigned long, long long);
extern long read(int, void *, unsigned long), write(int, const void *, unsigned long);
extern int fsctl(const char *, unsigned long, void *, unsigned);
extern int sysctlbyname(const char *, void *, unsigned long *, void *, unsigned long);
extern int printf(const char *, ...), snprintf(char *, unsigned long, const char *, ...);
extern int strcmp(const char *, const char *);
extern int memcmp(const void *, const void *, unsigned long);
extern void arc4random_buf(void *, unsigned long), sync(void);
extern int *__error(void);

#define DISK "/dev/rdisk0s1"
#define DATA_DEVICE "/dev/rdisk0s1s2"
#define DATA_MOUNT "/private/var"
#define LOCK "/var/run/ipad-partition.lock"
#define PENDING "/var/db/ipad-partition.pending"
#define RESERVE_MIB 1024ULL
#define MIN_MIB 256ULL
#define DKIOCGETBLOCKSIZE 0x40046418UL
#define DKIOCGETBLOCKCOUNT 0x40086419UL
#define HFSIOC_RESIZE_VOLUME 0x80086802UL
#define O_RDWR_SHLOCK (2 | 0x10)
#define O_LOCK_FILE (2 | 0x0200 | 0x0020 | 0x0004) /* O_RDWR | O_CREAT | O_EXLOCK | O_NONBLOCK */
#define O_WRITE_NEW (1 | 0x0200 | 0x0400)          /* O_WRONLY | O_CREAT | O_TRUNC */

static const unsigned char LINUX_FILESYSTEM[16] = {0xaf, 0x3d, 0xc6, 0x0f, 0x83, 0x84, 0x72, 0x47,
                                                   0x8e, 0x79, 0x3d, 0x69, 0xd8, 0x47, 0x7d, 0xe4};
/* Backup entries, backup header, primary header, primary entries: the order in which a new
 * table is written. iOS 5 reads the sectors around the backup copies as holes, so every
 * sector is read on its own, at the position the headers give. */
static u64 SECTORS[4] = {0, 0, GPT_PRIMARY_HEADER, GPT_PRIMARY_ENTRIES};
static const char *const SECTOR_NAMES[4] = {"backup-entries", "backup-header", "primary-header", "primary-entries"};
static unsigned char before[4][GPT_SECTOR], check[GPT_SECTOR], sector[GPT_SECTOR];
static struct gpt_plan plan;
static char flash[FLASH_TEXT_MAX];

static int supported_device(void)
{
    char model[32] = {0}, build[32] = {0};
    unsigned long ml = sizeof(model) - 1, bl = sizeof(build) - 1;
    if (sysctlbyname("hw.machine", model, &ml, 0, 0) || sysctlbyname("kern.osversion", build, &bl, 0, 0))
        return 0;
    printf("model=%s\nbuild=%s\n", model, build);
    if (strcmp(model, DEVICE_NAME) || strcmp(build, DEVICE_BUILD)) {
        printf("error=only an " DEVICE_NAME " on iOS " DEVICE_IOS " (" DEVICE_BUILD ") is supported\n");
        return 0;
    }
    return 1;
}

/* this boot's start, in seconds; 0 when it does not read */
static long boot_time(void)
{
    struct {
        long sec;
        int usec;
    } tv = {0, 0};
    unsigned long n = sizeof(tv);
    return sysctlbyname("kern.boottime", &tv, &n, 0, 0) ? 0 : tv.sec;
}

/* 1 when a table change made since this boot's start waits for a restart */
static int change_pending(void)
{
    char text[32] = {0};
    long n, then = 0;
    int fd = open(PENDING, 0);
    if (fd < 0)
        return 0;
    n = read(fd, text, sizeof(text) - 1);
    close(fd);
    for (long i = 0; i < n && text[i] >= '0' && text[i] <= '9'; i++)
        then = then * 10 + (text[i] - '0');
    return then && then == boot_time();
}

static void mark_pending(void)
{
    char text[32];
    int n = snprintf(text, sizeof(text), "%ld\n", boot_time()), fd = open(PENDING, O_WRITE_NEW, 0644);
    if (fd >= 0) {
        write(fd, text, (unsigned long)n);
        fsync(fd);
        close(fd);
    }
}

static int read_sector(int fd, unsigned char *out, u64 number)
{
    if (pread(fd, out, GPT_SECTOR, (long long)(number * GPT_SECTOR)) == GPT_SECTOR)
        return 1;
    printf("error=cannot read GPT sector %llu (errno %d)\n", number, *__error());
    return 0;
}

/* The four GPT sectors, the backup copies found through the headers. */
static int read_table(int fd)
{
    unsigned size = 0;
    u64 count = 0;
    if (ioctl(fd, DKIOCGETBLOCKSIZE, &size) || ioctl(fd, DKIOCGETBLOCKCOUNT, &count) || size != GPT_SECTOR) {
        printf("error=%s has %llu sectors of %u bytes; expected %u-byte sectors\n", DISK, count, size, GPT_SECTOR);
        return 0;
    }
    if (!read_sector(fd, before[2], GPT_PRIMARY_HEADER) || !read_sector(fd, before[3], GPT_PRIMARY_ENTRIES))
        return 0;
    SECTORS[1] = gpt_backup_header_sector(before[2], count);
    if (!SECTORS[1]) {
        printf("error=sector 1 does not hold a partition table for a disk of %llu sectors\n", count);
        return 0;
    }
    if (!read_sector(fd, before[1], SECTORS[1]))
        return 0;
    SECTORS[0] = gpt_backup_entries_sector(before[1]);
    if (!SECTORS[0]) {
        printf("error=the backup partition table header is not valid\n");
        return 0;
    }
    return read_sector(fd, before[0], SECTORS[0]);
}

struct hfs_size {
    u64 block, total, free;
};

static int read_hfs(struct hfs_size *hfs)
{
    const unsigned char *h = sector + 1024;
    int fd = open(DATA_DEVICE, 0);
    long n = fd < 0 ? -1 : pread(fd, sector, sizeof(sector), 0);
    if (fd >= 0)
        close(fd);
    if (n != sizeof(sector) || h[0] != 'H' || (h[1] != 'X' && h[1] != '+')) {
        printf("error=cannot read the HFS volume header of %s\n", DATA_DEVICE);
        return 0;
    }
    hfs->block = (u64)h[40] << 24 | h[41] << 16 | h[42] << 8 | h[43];
    hfs->total = (u64)h[44] << 24 | h[45] << 16 | h[46] << 8 | h[47];
    hfs->free = (u64)h[48] << 24 | h[49] << 16 | h[50] << 8 | h[51];
    return 1;
}

/* what partition N holds, from its first 4 KiB: "fs=N TYPE LABEL" */
static void describe_contents(unsigned n)
{
    char path[32], label[17];
    const unsigned char *s = sector + 1024;
    unsigned k = 0;
    int fd;
    long got;
    snprintf(path, sizeof(path), DISK "s%u", n);
    fd = open(path, 0);
    got = fd < 0 ? -1 : pread(fd, sector, sizeof(sector), 0);
    if (fd >= 0)
        close(fd);
    if (got != sizeof(sector)) {
        printf("fs=%u unreadable -\n", n);
        return;
    }
    if (s[56] == 0x53 && s[57] == 0xef) {
        for (; k < 16 && s[120 + k]; k++)
            label[k] = s[120 + k] > 32 && s[120 + k] < 127 ? (char)s[120 + k] : '_';
        label[k] = 0;
        printf("fs=%u ext %s\n", n, k ? label : "-");
    } else if (s[0] == 'H' && (s[1] == '+' || s[1] == 'X')) {
        printf("fs=%u hfs -\n", n);
    } else {
        int empty = 1;
        for (unsigned i = 0; i < sizeof(sector) && empty; i++)
            empty = !sector[i];
        printf("fs=%u %s -\n", n, empty ? "empty" : "unknown");
    }
}

/* the table read before, written over by the plan */
static int write_table(int fd)
{
    const unsigned char *after[4] = {plan.backup_entries, plan.backup_header, plan.primary_header,
                                     plan.primary_entries};
    for (unsigned i = 0; i < 4; ++i)
        if (!read_sector(fd, check, SECTORS[i]) || memcmp(check, before[i], GPT_SECTOR)) {
            printf("error=the partition table changed underneath; it was not written\n");
            return 13;
        }
    for (unsigned i = 0; i < 4; ++i) {
        long n = pwrite(fd, after[i], GPT_SECTOR, (long long)(SECTORS[i] * GPT_SECTOR));
        if (n != GPT_SECTOR) {
            printf("error=write of the %s (sector %llu) returned %ld (errno %d)\n", SECTOR_NAMES[i], SECTORS[i], n,
                   *__error());
            return i ? 14 : 15;
        }
        if (i == 0)
            mark_pending();
        printf("wrote=%s\n", SECTOR_NAMES[i]);
    }
    if (fsync(fd))
        printf("note=fsync of %s failed (errno %d)\n", DISK, *__error());
    for (unsigned i = 0; i < 4; ++i) {
        if (!read_sector(fd, check, SECTORS[i]))
            return 14;
        if (memcmp(check, after[i], GPT_SECTOR)) {
            printf("error=the %s does not read back as written\n", SECTOR_NAMES[i]);
            return 14;
        }
    }
    printf("read-back=as written\n");
    return 0;
}

/* N, of at most 20 decimal digits, or 0 when TEXT is not one */
static u64 number(const char *text)
{
    u64 n = 0;
    int digits = 0;
    for (; *text >= '0' && *text <= '9' && digits < 20; text++, digits++)
        n = n * 10 + (u64)(*text - '0');
    return *text || !digits ? 0 : n;
}

/* 1 to 36 letters, digits, '.', '_' or '-' */
static int name_ok(const char *name)
{
    unsigned n = 0;
    for (; name[n]; n++) {
        char c = name[n];
        if (n >= 36 || !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
                         c == '_' || c == '-'))
            return 0;
    }
    return n > 0;
}

static void print_plan(enum gpt_change change)
{
    printf("plan_data_mib=%llu %llu\n", (plan.data_last_before + 1 - plan.data_first) * GPT_SECTOR >> 20,
           (plan.data_last_after + 1 - plan.data_first) * GPT_SECTOR >> 20);
    printf("plan_range=%llu %llu %llu\n", plan.new_first, plan.new_last,
           (plan.new_last + 1 - plan.new_first) * GPT_SECTOR >> 20);
    printf("plan_change=%s\n", change == GPT_CHANGE_APPEND     ? "append"
                               : change == GPT_CHANGE_ADD_FREE ? "add-free"
                               : change == GPT_CHANGE_REMOVE   ? "remove"
                                                               : "rename");
}

enum command { STATUS, ADD, REMOVE, GROW };

int main(int argc, char **argv)
{
    struct gpt_table table;
    struct gpt_free free;
    struct gpt_request request = {.name = 0};
    struct hfs_size hfs = {0, 0, 0};
    enum gpt_error error;
    enum command command;
    char why[256];
    const char *name = 0;
    int yes = 0, keep_free = 0, fd, lock, result;
    u64 mib = 0;

    /* the command line */
    if (argc >= 2 && !strcmp(argv[1], "status") && argc == 2) {
        command = STATUS;
    } else if (argc >= 4 && !strcmp(argv[1], "add")) {
        command = ADD, name = argv[2], mib = number(argv[3]);
        yes = argc == 5 && !strcmp(argv[4], "--yes");
        if (!mib || argc > 5 || (argc == 5 && !yes))
            command = (enum command)-1;
    } else if (argc >= 3 && !strcmp(argv[1], "remove")) {
        command = REMOVE, name = argv[2];
        for (int i = 3; i < argc; i++) {
            if (!strcmp(argv[i], "--yes"))
                yes = 1;
            else if (!strcmp(argv[i], "--keep-free"))
                keep_free = 1;
            else
                command = (enum command)-1;
        }
    } else if (argc >= 2 && !strcmp(argv[1], "grow-data") && argc <= 3) {
        command = GROW;
        yes = argc == 3 && !strcmp(argv[2], "--yes");
        if (argc == 3 && !yes)
            command = (enum command)-1;
    } else {
        command = (enum command)-1;
    }
    if ((int)command < 0) {
        printf("error=usage: ipad-partition status | add NAME MIB [--yes] | remove NAME [--keep-free] [--yes] | "
               "grow-data [--yes]\n");
        return 2;
    }
    if (name && !name_ok(name)) {
        printf("error=a partition name is 1 to 36 letters, digits, '.', '_' or '-'\n");
        return 12;
    }

    if (!supported_device())
        return 10;
    if (ioreg_text("IOFlashStorageDevice", flash, sizeof(flash))) {
        printf("error=iOS does not describe its flash (no IOFlashStorageDevice); nothing was done\n");
        return 16;
    }
    if (flash_check(flash, FLASH_PROFILE, why, sizeof(why))) {
        printf("error=this iPad's flash is not the supported one (%s); nothing was done\n", why);
        return 16;
    }
    printf("flash=supported\n");
    lock = open(LOCK, O_LOCK_FILE, 0600);
    if (lock < 0) {
        printf("error=another ipad-partition is running\n");
        return 17;
    }
    int pending = change_pending();
    printf("pending=%s\n", pending ? "yes" : "no");
    /* iOS refuses a plain read-write open of this in-use device (EBUSY); it grants one that
     * takes a shared lock */
    fd = open(DISK, yes && command != GROW ? O_RDWR_SHLOCK : 0);
    if (fd < 0) {
        printf("error=cannot open %s (errno %d); run as root\n", DISK, *__error());
        return 10;
    }
    if (!read_table(fd))
        return 10;
    error = gpt_read(before[2], before[3], before[0], before[1], &table);
    if (error) {
        printf("error=%s\n", gpt_error_text(error));
        return 11;
    }
    if (table.entries < 2 || strcmp(table.entry[1].name, "Data")) {
        printf("error=the second partition is not Data\n");
        return 11;
    }
    for (unsigned i = 0; i < table.entries; ++i)
        printf("partition=%u %s %llu %llu %llu\n", i + 1, table.entry[i].name, table.entry[i].first,
               table.entry[i].last, (table.entry[i].last + 1 - table.entry[i].first) * GPT_SECTOR >> 20);
    for (unsigned i = 2; i < table.entries; ++i)
        describe_contents(i + 1);
    u64 chunk = gpt_chunk_sectors(before[2]), chunk_mib = chunk * GPT_SECTOR >> 20;
    unsigned shift = 0;
    while (shift < 63 && (1ULL << shift) < chunk_mib)
        shift++;
    if (!chunk_mib || (1ULL << shift) != chunk_mib) {
        printf("error=the LwVM chunk is not a power of two MiB\n");
        return 11;
    }
    printf("chunk_mib=%llu\n", chunk_mib);
    u64 largest_free = 0;
    if (gpt_free_ranges(before[2], before[3], before[0], before[1], &free) == GPT_OK)
        for (unsigned r = 0; r < free.count; ++r) {
            u64 m = (free.range[r].last + 1 - free.range[r].first) * GPT_SECTOR >> 20 >> shift << shift;
            printf("free=%llu %llu %llu\n", free.range[r].first, free.range[r].last, m);
            if (m > largest_free)
                largest_free = m;
        }
    for (unsigned i = 0; i < table.entries; ++i)
        if (!strcmp(table.entry[i].name, "Linux")) {
            printf("linux=present\nlinux_device=%ss%u\nlinux_mib=%llu\n", DISK, i + 1,
                   (table.entry[i].last + 1 - table.entry[i].first) * GPT_SECTOR >> 20);
            break;
        }
    if (!read_hfs(&hfs))
        return 11;
    u64 fs = hfs.total * hfs.block, free_mib = hfs.free * hfs.block >> 20;
    u64 data_bytes = (table.entry[1].last + 1 - table.entry[1].first) * GPT_SECTOR;
    printf("data_fs_mib=%llu\ndata_free_mib=%llu\ndata_mib=%llu\n", fs >> 20, free_mib, data_bytes >> 20);
    int data_grow = fs < data_bytes, data_odd = fs > data_bytes;
    if (data_grow)
        printf("data_grow_mib=%llu\n", (data_bytes - fs) >> 20);
    /* whole chunks, Data keeping RESERVE_MIB free after giving up the part of a chunk it ends with */
    u64 keep_mib = RESERVE_MIB + (((data_bytes & ((chunk_mib << 20) - 1)) + (1 << 20) - 1) >> 20);
    u64 from_data = free_mib > keep_mib ? (free_mib - keep_mib) >> shift << shift : 0;
    u64 max = from_data > largest_free ? from_data : largest_free;
    u64 min = (MIN_MIB + chunk_mib - 1) >> shift << shift;
    printf("min_mib=%llu\nmax_mib=%llu\nmax_free_mib=%llu\nmax_data_mib=%llu\nreserve_mib=%llu\n", min, max,
           largest_free, from_data, RESERVE_MIB);
    if (data_odd) {
        printf("error=the Data filesystem is larger than its partition; nothing can be done safely\n");
        return 11;
    }
    if (command == STATUS)
        return 0;
    if (command != GROW && pending) {
        printf("error=a partition table change waits for a restart; restart the iPad first\n");
        return 17;
    }
    if (command != GROW && data_grow) {
        printf("error=the Data filesystem does not fill its partition: run grow-data first\n");
        return 11;
    }

    if (command == GROW) {
        if (!data_grow) {
            printf("result=Data already fills its partition; nothing to do\n");
            return 0;
        }
        if (pending) {
            printf("error=the table change that gave Data its new size waits for a restart; restart first\n");
            return 17;
        }
        printf("plan_grow=%llu %llu\n", fs >> 20, data_bytes >> 20);
        if (!yes) {
            printf("result=planned; nothing was written\n");
            return 0;
        }
        u64 target = data_bytes;
        if (fsctl(DATA_MOUNT, HFSIOC_RESIZE_VOLUME, &target, 0)) {
            printf("error=the HFS resize was refused (errno %d); nothing was changed\n", *__error());
            return 13;
        }
        sync();
        if (!read_hfs(&hfs) || hfs.total * hfs.block != target) {
            printf("error=the HFS volume does not report the new size\n");
            return 13;
        }
        printf("result=done; Data's filesystem is %llu MiB\n", target >> 20);
        return 0;
    }

    enum gpt_change change;
    if (command == REMOVE) {
        error = gpt_plan_remove(before[2], before[3], before[0], before[1], name, !keep_free, &plan);
        change = GPT_CHANGE_REMOVE;
        if (error == GPT_NOT_FOUND || error == GPT_PROTECTED) {
            printf("error=%s\n", gpt_error_text(error));
            return 12;
        }
    } else {
        if (mib < min || (mib >> shift << shift) != mib || mib > max) {
            printf("error=%llu MiB is not possible here: from %llu to %llu MiB, in steps of %llu MiB\n", mib, min, max,
                   chunk_mib);
            return 12;
        }
        request.name = name;
        request.sectors = mib << 20 >> 12; /* 4096-byte sectors */
        for (unsigned i = 0; i < 16; ++i)
            request.type_guid[i] = LINUX_FILESYSTEM[i];
        arc4random_buf(request.unique_guid, 16);
        request.unique_guid[7] = (request.unique_guid[7] & 0x0f) | 0x40; /* version 4 */
        request.unique_guid[8] = (request.unique_guid[8] & 0x3f) | 0x80;
        change = GPT_CHANGE_ADD_FREE;
        error = mib <= largest_free ? gpt_plan_add_free(before[2], before[3], before[0], before[1], &request, &plan)
                                    : GPT_NO_ROOM;
        if (error == GPT_NO_ROOM) {
            if (mib > from_data) {
                printf("error=%llu MiB does not fit: Data can give %llu MiB, the largest free range is %llu MiB\n",
                       mib, from_data, largest_free);
                return 12;
            }
            change = GPT_CHANGE_APPEND;
            error = gpt_plan_append(before[2], before[3], before[0], before[1], &request, &plan);
        }
        if (error == GPT_ALREADY_PRESENT) {
            printf("error=%s\n", gpt_error_text(error));
            return 12;
        }
    }
    if (error) {
        printf("error=%s\n", gpt_error_text(error));
        return 11;
    }
    if (gpt_plan_check(before[2], before[3], before[0], before[1], change, &plan)) {
        printf("error=%s\n", gpt_error_text(GPT_PLAN_INVALID));
        return 11;
    }
    print_plan(change);
    if (command == ADD)
        printf("plan_device=%ss%u\n", DISK, table.entries + 1);
    printf("plan_check=passed\n");
    if (!yes) {
        printf("result=planned; nothing was written\n");
        return 0;
    }

    if (change == GPT_CHANGE_APPEND) {
        u64 target = (plan.data_last_after + 1 - plan.data_first) * GPT_SECTOR;
        if (fsctl(DATA_MOUNT, HFSIOC_RESIZE_VOLUME, &target, 0)) {
            printf("error=the HFS resize was refused (errno %d); nothing else was changed\n", *__error());
            return 13;
        }
        sync();
        if (!read_hfs(&hfs) || hfs.total * hfs.block != target) {
            printf("error=the HFS volume does not report the new size; the partition table was not touched\n");
            return 13;
        }
        printf("resized=Data %llu MiB\n", target >> 20);
    }
    result = write_table(fd);
    if (result)
        return result;
    close(fd);
    sync();
    if (command == ADD)
        printf("result=done; restart the iPad: the partition %s is then /dev/disk0s1s%u\n", name, table.entries + 1);
    else
        printf("result=done; restart the iPad%s\n",
               plan.data_last_after != plan.data_last_before ? ", then grow Data over the freed range (grow-data)" : "");
    return 0;
}
