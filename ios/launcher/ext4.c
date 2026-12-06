/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * A read-only ext4 file reader for the boot helper: iOS 5 has no ext4, but
 * it shows the NAND's Linux partition as a raw device (/dev/rdisk0s1s3),
 * and the kernel Linux boots lives in that partition's ext4.
 *
 * Only whole 4 KiB blocks at 4 KiB offsets are read (a raw device's rule);
 * only 4 KiB file system blocks, extent-mapped regular files and
 * directories, and the features mke2fs gives an ext4 today.  A journal that
 * still needs recovery is refused: the newest data may be in it.
 *
 * The includer provides
 *   static int ext4_dev_read(unsigned long long off, void *buf, unsigned long len);
 * returning 0 when LEN bytes at OFF were read.
 */
#define EXT4_BS 4096u

#define EXT4_IN_FILETYPE 0x0002u
#define EXT4_IN_RECOVER 0x0004u
#define EXT4_IN_EXTENTS 0x0040u
#define EXT4_IN_64BIT 0x0080u
#define EXT4_IN_FLEX_BG 0x0200u
#define EXT4_IN_CSUM_SEED 0x2000u
#define EXT4_IN_LARGEDIR 0x4000u
#define EXT4_IN_KNOWN (EXT4_IN_FILETYPE | EXT4_IN_RECOVER | EXT4_IN_EXTENTS | EXT4_IN_64BIT | \
		       EXT4_IN_FLEX_BG | EXT4_IN_CSUM_SEED | EXT4_IN_LARGEDIR)

struct ext4 {
	unsigned int inodes_per_group, inode_size, desc_size, first_data_block;
	unsigned long long blocks;
	int ext;			/* ext4_open found an ext2/3/4 superblock */
	char label[17];			/* its volume label, printable ASCII */
	unsigned char blk[EXT4_BS];	/* scratch: one block */
};

static unsigned int e4_le16(const unsigned char *p) { return p[0] | p[1] << 8; }
static unsigned int e4_le32(const unsigned char *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (unsigned int)p[3] << 24;
}

/* A / B into *Q, the remainder returned: the A4 has no divide instruction,
 * and the helper links no runtime that provides one */
static unsigned int e4_divmod(unsigned int a, unsigned int b, unsigned int *q)
{
	unsigned int r = 0, quot = 0;
	for (int i = 31; i >= 0; i--) {
		r = r << 1 | (a >> i & 1);
		if (r >= b) {
			r -= b;
			quot |= 1u << i;
		}
	}
	*q = quot;
	return r;
}

static int e4_block(struct ext4 *fs, unsigned long long b, unsigned char *buf)
{
	if (b >= fs->blocks)
		return -1;
	return ext4_dev_read(b * EXT4_BS, buf, EXT4_BS);
}

/* 0, or why the file system is not one this reader takes */
static const char *ext4_open(struct ext4 *fs)
{
	const unsigned char *s = fs->blk + 1024;
	unsigned int incompat;
	fs->ext = 0;
	fs->label[0] = 0;
	if (ext4_dev_read(0, fs->blk, EXT4_BS))
		return "the partition does not read";
	if (e4_le16(s + 56) != 0xef53)
		return "no ext4 on the partition";
	fs->ext = 1;
	for (unsigned int i = 0; i < 16 && s[120 + i]; i++)
		fs->label[i] = s[120 + i] >= 32 && s[120 + i] < 127 ? (char)s[120 + i] : '?', fs->label[i + 1] = 0;
	if (e4_le32(s + 24) != 2)
		return "not 4 KiB blocks";
	incompat = e4_le32(s + 96);
	if (incompat & ~EXT4_IN_KNOWN)
		return "an ext4 feature this reader does not know";
	if (incompat & EXT4_IN_RECOVER)
		return "its journal needs recovery (Linux did not stop cleanly)";
	if (!(incompat & EXT4_IN_EXTENTS))
		return "no extents";
	fs->blocks = e4_le32(s + 4) | (incompat & EXT4_IN_64BIT ? (unsigned long long)e4_le32(s + 0x150) << 32 : 0);
	fs->inodes_per_group = e4_le32(s + 40);
	fs->inode_size = e4_le16(s + 88);
	fs->desc_size = incompat & EXT4_IN_64BIT ? e4_le16(s + 254) : 32;
	fs->first_data_block = e4_le32(s + 20);
	if (!fs->inodes_per_group || fs->inode_size < 128 || fs->inode_size > EXT4_BS ||
	    fs->inode_size & (fs->inode_size - 1) || fs->desc_size < 32 || fs->desc_size > 1024 ||
	    fs->desc_size & (fs->desc_size - 1))
		return "a superblock this reader does not take";
	return 0;
}

/* inode INO's 160 first bytes into IN */
static int ext4_inode(struct ext4 *fs, unsigned int ino, unsigned char *in)
{
	unsigned int g, idx, per, gblock;
	unsigned long long table, off;
	const unsigned char *d;
	if (!ino)
		return -1;
	idx = e4_divmod(ino - 1, fs->inodes_per_group, &g);
	e4_divmod(EXT4_BS, fs->desc_size, &per);
	d = fs->blk + e4_divmod(g, per, &gblock) * fs->desc_size;
	if (e4_block(fs, fs->first_data_block + 1 + gblock, fs->blk))
		return -1;
	table = e4_le32(d + 8) | (fs->desc_size >= 64 ? (unsigned long long)e4_le32(d + 0x28) << 32 : 0);
	off = (unsigned long long)idx * fs->inode_size;
	if (e4_block(fs, table + off / EXT4_BS, fs->blk))
		return -1;
	for (unsigned int i = 0; i < 160 && i < fs->inode_size; i++)
		in[i] = fs->blk[off % EXT4_BS + i];
	return 0;
}

/* the extent tree at NODE (an inode's i_block or a tree block) into OUT,
 * LEN bytes of file; blocks not mapped, or mapped uninitialised, read 0 */
static int ext4_extents(struct ext4 *fs, const unsigned char *node, unsigned int depth_left,
			unsigned char *out, unsigned long long len)
{
	unsigned int n = e4_le16(node + 2), depth = e4_le16(node + 6);
	unsigned char *child;
	if (e4_le16(node) != 0xf30a || depth > depth_left)
		return -1;
	for (unsigned int i = 0; i < n; i++) {
		const unsigned char *e = node + 12 + 12 * i;
		unsigned long long start = e4_le32(e + 8) | (unsigned long long)e4_le16(e + 6) << 32;
		unsigned long long lb = e4_le32(e), cnt;
		if (depth) {
			start = e4_le32(e + 4) | (unsigned long long)e4_le16(e + 8) << 32;
			child = malloc(EXT4_BS);
			if (!child)
				return -1;
			if (e4_block(fs, start, child) || ext4_extents(fs, child, depth - 1, out, len)) {
				free(child);
				return -1;
			}
			free(child);
			continue;
		}
		cnt = e4_le16(e + 4);
		if (cnt > 32768)
			continue;		/* uninitialised: zeros, as the buffer holds */
		for (unsigned long long k = 0; k < cnt && (lb + k) * EXT4_BS < len; k++) {
			unsigned long long at = (lb + k) * EXT4_BS;
			if (len - at >= EXT4_BS) {
				if (e4_block(fs, start + k, out + at))
					return -1;
			} else {
				if (e4_block(fs, start + k, fs->blk))
					return -1;
				for (unsigned long long j = 0; j < len - at; j++)
					out[at + j] = fs->blk[j];
			}
		}
	}
	return 0;
}

/* inode INO's contents, at most MAX bytes: malloc'd, its size in *LEN */
static unsigned char *ext4_file(struct ext4 *fs, unsigned int ino, unsigned int mode,
				unsigned long long max, unsigned long long *len)
{
	unsigned char in[160], *out;
	unsigned long long size;
	if (ext4_inode(fs, ino, in) || (e4_le16(in) & 0xf000) != mode || !(e4_le32(in + 0x20) & 0x80000))
		return 0;
	size = e4_le32(in + 4) | (unsigned long long)e4_le32(in + 0x6c) << 32;
	if (size > max)
		return 0;
	out = malloc(size + 1);
	if (!out)
		return 0;
	for (unsigned long long i = 0; i < size; i++)
		out[i] = 0;
	if (ext4_extents(fs, in + 0x28, 4, out, size)) {
		free(out);
		return 0;
	}
	*len = size;
	return out;
}

/* PATH's inode ("/boot/payload.bin"), or 0 */
static unsigned int ext4_lookup(struct ext4 *fs, const char *path)
{
	unsigned int ino = 2;
	while (*path) {
		const char *name;
		unsigned int nl = 0, found = 0;
		unsigned long long len, at = 0;
		unsigned char *dir;
		while (*path == '/')
			path++;
		if (!*path)
			break;
		name = path;
		while (path[nl] && path[nl] != '/')
			nl++;
		path += nl;
		dir = ext4_file(fs, ino, 0x4000, 16u << 20, &len);
		if (!dir)
			return 0;
		while (at + 8 <= len && !found) {
			const unsigned char *e = dir + at;
			unsigned int rl = e4_le16(e + 4), ei = e4_le32(e), el = e[6], same = el == nl;
			if (rl < 8 || at + rl > len)
				break;
			for (unsigned int i = 0; same && i < nl; i++)
				same = e[8 + i] == (unsigned char)name[i];
			if (ei && same && 8 + el <= rl)
				found = ei;
			at += rl;
		}
		free(dir);
		if (!found)
			return 0;
		ino = found;
	}
	return ino;
}
