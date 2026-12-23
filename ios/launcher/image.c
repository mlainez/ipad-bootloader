/* SPDX-License-Identifier: GPL-2.0-only */
/* An image from a stream into a partition: raw, or Android's sparse format, in which fastboot
 * sends an image larger than one download piece by piece. Included by the helper, and by its
 * host test, after they define
 *
 *   long image_in(void *p, unsigned long n)     N bytes of the stream; fewer only at its end, -1
 *                                               on an error
 *   int image_out(unsigned long long at, const unsigned char *p, unsigned long n)
 *                                               whole 4096-byte blocks written at AT and read
 *                                               back the same: 0
 */
enum { IMAGE_BLOCK = 4096, IMAGE_PIECE = 1 << 20 };

static unsigned int image_le32(const unsigned char *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (unsigned int)p[3] << 24;
}

static const char image_short[] = "the image ends early; the partition is written only in part";
static const char image_failed[] = "the partition did not take the image: it does not read back the same";
static const char image_large[] = "the image is larger than the partition";
static const char image_form[] = "the sparse image is not valid";

/* N bytes at AT, each block of them filled with the four bytes at FILL */
static const char *image_fill(unsigned long long at, unsigned long long n, const unsigned char fill[4],
			      unsigned char *piece)
{
	for (unsigned long i = 0; i < IMAGE_PIECE; i++)
		piece[i] = fill[i & 3];
	while (n) {
		unsigned long k = n < IMAGE_PIECE ? (unsigned long)n : IMAGE_PIECE;
		if (image_out(at, piece, k))
			return image_failed;
		at += k;
		n -= k;
	}
	return 0;
}

/* The stream into a partition of LIMIT bytes, with PIECE (IMAGE_PIECE bytes) as room. 0, or
 * why not; *DONE: the bytes written. A sparse image's size is checked before anything is
 * written; a block it does not care about keeps what the partition holds. */
static const char *image_write(unsigned long long limit, unsigned char *piece, unsigned long long *done)
{
	unsigned char head[28];
	unsigned long long at = 0, total;
	unsigned int chunks;
	long r = image_in(head, sizeof(head));
	*done = 0;
	if (r != (long)sizeof(head))
		return "there is no image";
	if (image_le32(head) != 0xed26ff3a) {
		unsigned long have = sizeof(head);
		for (unsigned long i = 0; i < have; i++)
			piece[i] = head[i];
		for (;;) {
			unsigned long n;
			r = image_in(piece + have, IMAGE_PIECE - have);
			if (r < 0)
				return image_short;
			n = have + (unsigned long)r;
			if (!n)
				return 0;
			have = 0;
			while (n & (IMAGE_BLOCK - 1))
				piece[n++] = 0;
			if (n > limit - at)
				return image_large;
			if (image_out(at, piece, n))
				return image_failed;
			at += n;
			*done = at;
			if (n < IMAGE_PIECE)
				return 0;
		}
	}
	/* version 1.x, a 28-byte header, 12-byte chunk headers, 4096-byte blocks */
	if (head[4] != 1 || head[5] || head[8] != 28 || head[9] || head[10] != 12 || head[11] ||
	    image_le32(head + 12) != IMAGE_BLOCK)
		return image_form;
	total = (unsigned long long)image_le32(head + 16) * IMAGE_BLOCK;
	chunks = image_le32(head + 20);
	if (total > limit)
		return image_large;
	while (chunks--) {
		unsigned int type, size;
		unsigned long long n;
		const char *why;
		if (image_in(head, 12) != 12)
			return image_short;
		type = head[0] | head[1] << 8;
		n = (unsigned long long)image_le32(head + 4) * IMAGE_BLOCK;
		size = image_le32(head + 8);
		if (n > total - at)
			return image_form;
		if (type == 0xcac1) {		/* raw */
			if (size != n + 12)
				return image_form;
			for (unsigned long long left = n; left;) {
				unsigned long k = left < IMAGE_PIECE ? (unsigned long)left : IMAGE_PIECE;
				if (image_in(piece, k) != (long)k)
					return image_short;
				if (image_out(at, piece, k))
					return image_failed;
				at += k;
				left -= k;
				*done += k;
			}
		} else if (type == 0xcac2) {	/* four bytes, repeated */
			if (size != 16 || image_in(head, 4) != 4)
				return image_form;
			why = image_fill(at, n, head, piece);
			if (why)
				return why;
			at += n;
			*done += n;
		} else if (type == 0xcac3) {	/* do not care */
			if (size != 12)
				return image_form;
			at += n;
		} else if (type == 0xcac4) {	/* a CRC of the image so far: read back instead */
			if (size != 16 || image_in(head, 4) != 4)
				return image_form;
		} else {
			return image_form;
		}
	}
	return 0;
}
