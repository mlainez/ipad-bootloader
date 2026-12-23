// SPDX-License-Identifier: GPL-2.0-only
/* The boot prompt's screens as the upright iPad shows them, drawn by screen.c, written to
 * DIR as portrait PPMs: scripts/screenshots turns them into the README's pictures. */
#include "screen.h"

#include <stdio.h>
#include <stdlib.h>

#define SW 1024
#define SH 768
static uint32_t px[SH][SW];
static const struct canvas c = {(uint8_t *)px, SW, SH, sizeof(px[0])};

static void save(const char *dir, const char *name)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.ppm", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) {
        perror(path);
        exit(1);
    }
    fprintf(f, "P6\n%u %u\n255\n", SH, SW);
    for (unsigned y = 0; y < SW; y++)
        for (unsigned x = 0; x < SH; x++) {
            uint32_t p = px[SH - 1 - x][y];
            fputc(p >> 16 & 0xff, f);
            fputc(p >> 8 & 0xff, f);
            fputc(p & 0xff, f);
        }
    fclose(f);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: screenshots DIR\n");
        return 2;
    }
    static const struct menu_entry systems[] = {
        {"Nerves", "Partition 3 (Nerves), its own launcher"},
        {"Buildroot", "Partition 4 (Buildroot)"},
    };
    static const char *const why[] = {"Linux (partition 4): no /boot/payload.bin",
                                      "Debian (partition 5): its journal needs recovery"};
    static const struct partition_row rows[] = {
        {"System", "1.0 GB", 0}, {"Data", "12.7 GB", 0}, {"Nerves", "1.0 GB", 1}};
    screen_menu(&c, systems, 2, 1, 6000, 15000);
    save(argv[1], "1-menu");
    screen_countdown(&c, 2000, 5000);
    save(argv[1], "2-countdown");
    screen_starting(&c);
    save(argv[1], "3-starting");
    screen_bootloader(&c, "Home button pressed");
    save(argv[1], "4-stopped");
    screen_nothing(&c, why, 2);
    save(argv[1], "5-nothing");
    screen_fastboot(&c, "Requested by a computer", 0, rows, 3);
    save(argv[1], "6-fastboot");
    return 0;
}
