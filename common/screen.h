/* SPDX-License-Identifier: GPL-2.0-only */
/* The boot prompt's screens. Pure: they draw into the memory they are given; ipad-boot.c
 * maps the display there. */
#ifndef SCREEN_H
#define SCREEN_H

#include <stddef.h>
#include <stdint.h>

/* SW x SH pixels of 4 bytes (BGRA, as IOMobileFramebuffer's surface), BPR bytes a row. The
 * upright iPad (Home button at the bottom) sees the surface turned: portrait pixel (x, y) is
 * the surface's column y of row SH - 1 - x, so portrait is SH wide and SW high. */
struct canvas {
    uint8_t *base;
    unsigned sw, sh, bpr;
};

static inline unsigned canvas_width(const struct canvas *c) { return c->sh; }
static inline unsigned canvas_height(const struct canvas *c) { return c->sw; }

/* A glyph: its box's offset from the pen on the baseline, its size, the pen's advance, and
 * where its 4-bit coverage starts in the font's data. */
struct glyph {
    int8_t x, y;
    uint8_t w, h, advance;
    uint32_t offset;
};

struct font {
    const struct glyph *glyphs; /* 0x20..0x7e */
    const unsigned char *data;
    uint8_t ascent, descent;
};

extern const struct font font_title, font_body, font_label, font_small;

/* colours, BGRA as 0xAARRGGBB */
#define RGB(r, g, b) (0xff000000u | (uint32_t)(r) << 16 | (uint32_t)(g) << 8 | (uint32_t)(b))

void canvas_fill(const struct canvas *c, uint32_t colour);
/* A rounded rectangle, anti-aliased, of corner radius R. */
void canvas_round_rect(const struct canvas *c, int x, int y, int w, int h, int r, uint32_t colour);
/* TEXT's width in FONT (printable ASCII; anything else counts as a space) */
unsigned text_width(const struct font *f, const char *text);
/* TEXT with its baseline at Y, starting at X, or centred across the width when X < 0. */
void canvas_text(const struct canvas *c, const struct font *f, int x, int y, uint32_t colour, const char *text);

/* The autoboot countdown: MS of TOTAL milliseconds gone. */
void screen_countdown(const struct canvas *c, unsigned ms, unsigned total);
/* "Linux in N s": the whole seconds left of TOTAL after MS, rounded up (at most 999) */
void screen_autoboot_line(char line[32], unsigned ms, unsigned total);
/* Autoboot stopped: why (a short label), and how to reach iOS. */
void screen_bootloader(const struct canvas *c, const char *reason);
/* Linux is being booted. */
void screen_starting(const struct canvas *c);

#endif
