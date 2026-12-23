// SPDX-License-Identifier: GPL-2.0-only
/* Host test of screen.c: the portrait mapping measured on the iPad 1 (the surface's first
 * pixel at the top right of the upright iPad), the countdown's text, every screen inside
 * the display. With a directory argument it also writes each screen there as a portrait
 * PPM, to look at. */
#include "screen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failed;
#define CHECK(x) do { if (!(x)) { printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #x); failed = 1; } } while (0)

#define SW 1024
#define SH 768
static uint32_t px[SH][SW + 16];       /* rows of SW pixels and padding, as bytes-per-row allows */
static const struct canvas c = {(uint8_t *)px, SW, SH, sizeof(px[0])};

static uint32_t at(unsigned x, unsigned y) { return px[SH - 1 - x][y]; }

/* lit pixels' portrait bounding box; the padding never written */
static unsigned box(unsigned *x0, unsigned *x1, unsigned *y0, unsigned *y1)
{
    unsigned n = 0;
    *x0 = *y0 = ~0u, *x1 = *y1 = 0;
    for (unsigned x = 0; x < SH; x++)
        for (unsigned y = 0; y < SW; y++)
            if (at(x, y) != RGB(0, 0, 0)) {
                n++;
                if (x < *x0) *x0 = x;
                if (x > *x1) *x1 = x;
                if (y < *y0) *y0 = y;
                if (y > *y1) *y1 = y;
            }
    for (unsigned r = 0; r < SH; r++)
        for (unsigned i = SW; i < SW + 16; i++)
            CHECK(px[r][i] == 0x5a5a5a5au);
    return n;
}

static void save(const char *dir, const char *name)
{
    char path[512];
    if (!dir)
        return;
    snprintf(path, sizeof(path), "%s/%s.ppm", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f)
        return;
    fprintf(f, "P6 %u %u 255\n", SH, SW);
    for (unsigned y = 0; y < SW; y++)
        for (unsigned x = 0; x < SH; x++) {
            uint32_t p = at(x, y);
            unsigned char rgb[3] = {(unsigned char)(p >> 16), (unsigned char)(p >> 8), (unsigned char)p};
            fwrite(rgb, 1, 3, f);
        }
    fclose(f);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : 0;
    unsigned x0, x1, y0, y1;
    char line[32];
    memset(px, 0x5a, sizeof(px));

    /* the mapping: a 2 x 2 square at portrait (0, 0), the top left, lands at the surface's
     * last row, first column */
    canvas_fill(&c, RGB(0, 0, 0));
    CHECK(box(&x0, &x1, &y0, &y1) == 0);
    canvas_round_rect(&c, 0, 0, 2, 2, 0, RGB(255, 255, 255));
    CHECK(box(&x0, &x1, &y0, &y1) == 4 && x0 == 0 && x1 == 1 && y0 == 0 && y1 == 1);
    CHECK(px[SH - 1][0] == RGB(255, 255, 255) && px[SH - 2][1] == RGB(255, 255, 255));

    screen_autoboot_line(line, 0, 5000);
    CHECK(!strcmp(line, "Linux in 5 s"));
    screen_autoboot_line(line, 1, 5000);
    CHECK(!strcmp(line, "Linux in 5 s"));
    screen_autoboot_line(line, 1000, 5000);
    CHECK(!strcmp(line, "Linux in 4 s"));
    screen_autoboot_line(line, 4999, 5000);
    CHECK(!strcmp(line, "Linux in 1 s"));
    screen_autoboot_line(line, 6000, 5000);
    CHECK(!strcmp(line, "Linux in 0 s"));
    screen_autoboot_line(line, 0, 305000);
    CHECK(!strcmp(line, "Linux in 305 s"));
    screen_autoboot_line(line, 0, 4000000);
    CHECK(!strcmp(line, "Linux in 999 s"));

    /* every screen within the display with a margin */
    screen_countdown(&c, 1800, 5000);
    CHECK(box(&x0, &x1, &y0, &y1) > 0 && x0 >= 16 && x1 <= SH - 17 && y1 < SW - 16);
    save(dir, "countdown");
    screen_bootloader(&c, "Home button pressed");
    CHECK(box(&x0, &x1, &y0, &y1) > 0 && x0 >= 16 && x1 <= SH - 17 && y1 < SW - 16);
    save(dir, "bootloader");
    {
        static const struct partition_row rows[] = {
            {"System", "1.0 GB", 0}, {"Data", "12.7 GB", 0}, {"Nerves", "1.0 GB", 1},
            {"A name as long as they come, 36 chars", "256 MB", 1}, {"Fifth", "64 MB", 1}, {"Sixth", "64 MB", 1},
            {"Seventh", "not shown", 1}};
        for (unsigned n = 0; n <= 7; n++) {
            screen_fastboot(&c, "Too many failed boots", n & 1 ? "Reading a name as long as they come: 12 of 13104 MB" : 0,
                            rows, n);
            CHECK(box(&x0, &x1, &y0, &y1) > 0 && x0 >= 16 && x1 <= SH - 17 && y1 < SW - 16);
        }
        screen_fastboot(&c, "Requested by a computer", "Reading Nerves: 448 of 1024 MB", rows, 3);
        save(dir, "fastboot");
    }
    screen_starting(&c);
    CHECK(box(&x0, &x1, &y0, &y1) > 0 && x0 >= 16 && x1 <= SH - 17);
    save(dir, "starting");
    {
        static const char *const why[] = {"Linux (partition 3): no /boot/payload.bin",
                                          "Debian (partition 4): its journal needs recovery (Linux did not stop "
                                          "cleanly), far too long for one line",
                                          "Alpine (partition 5): /boot/payload.bin is not a payload", "four", "five"};
        screen_nothing(&c, why, 5);
        CHECK(box(&x0, &x1, &y0, &y1) > 0 && x0 >= 16 && x1 <= SH - 17 && y1 < SW - 16);
        save(dir, "nothing");
        screen_nothing(&c, why, 0);
        CHECK(box(&x0, &x1, &y0, &y1) > 0 && x0 >= 16 && x1 <= SH - 17 && y1 < SW - 16);
    }
    {
        static const struct menu_entry systems[] = {
            {"Nerves", "Linux, partition 3"},
            {"Buildroot", "Root, partition 4"},
            {"Debian bookworm with a very long label that will not fit in one row", "Debian, partition 5"},
            {"Alpine", "Alpine, partition 6"},
            {"Fifth", "not shown"},
        };
        for (unsigned n = 1; n <= 5; n++) {
            screen_menu(&c, systems, n, n > 1 ? 1 : 0, 1800, 5000);
            CHECK(box(&x0, &x1, &y0, &y1) > 0 && x0 >= 16 && x1 <= SH - 17 && y1 < SW - 16);
        }
        screen_menu(&c, systems, 3, 1, 1800, 5000);
        save(dir, "menu");
        /* each row's middle hits that row; above, below, beside and the fifth row miss */
        for (int r = 0; r < 4; r++)
            CHECK(screen_menu_hit(&c, 4, 384, 300 + 104 * r + 52) == r);
        CHECK(screen_menu_hit(&c, 4, 384, 299) == -1 && screen_menu_hit(&c, 4, 384, 300 + 104 * 4) == -1);
        CHECK(screen_menu_hit(&c, 4, 40, 352) == -1 && screen_menu_hit(&c, 4, 730, 352) == -1);
        CHECK(screen_menu_hit(&c, 5, 384, 300 + 104 * 4 + 52) == -1);
        CHECK(screen_menu_hit(&c, 2, 384, 300 + 104 * 2 + 52) == -1);
    }
    if (!failed)
        printf("screen: the portrait mapping, the countdown's text and every screen within the display\n");
    return failed;
}
