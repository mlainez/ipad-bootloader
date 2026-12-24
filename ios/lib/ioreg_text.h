/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef IOREG_TEXT_H
#define IOREG_TEXT_H

/* Longer values are cut to this size, the end included; at most 4096, 256 unless set. */
extern unsigned long ioreg_value_size;

/* The properties of the first IORegistry entry of CLASS, as text into OUT (see
 * ioreg_text.c). 0, or -1 when there is no such entry, it cannot be read or the text does
 * not fit. */
int ioreg_text(const char *class, char *out, unsigned long size);

#endif
