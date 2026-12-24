// SPDX-License-Identifier: GPL-2.0-only
/* ipad-ioreg CLASS: the properties of the first IORegistry entry of CLASS as "key=value"
 * lines (ios/lib/ioreg_text.c), for the installer on the computer to check: the flash
 * (IOFlashStorageDevice), the battery (IOPMPowerSource). Exit status 1 when there is no
 * such entry or it does not fit. */
#include "ioreg_text.h"

extern long write(int, const void *, unsigned long);

static char text[65536];

int main(int argc, char **argv)
{
    unsigned long n = 0;
    if (argc != 2)
        return 2;
    ioreg_value_size = 4096;
    if (ioreg_text(argv[1], text, sizeof(text)))
        return 1;
    while (text[n])
        n++;
    write(1, text, n);
    return 0;
}
