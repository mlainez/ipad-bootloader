/* SPDX-License-Identifier: GPL-2.0-only */
/* The iPad1,1 (K48AP) on iOS 5.1.1 (9B206): what the shared iOS programs (common/, ios/)
 * need to know about it. device.conf holds the same identity for the host tools. */
#ifndef DEVICE_H
#define DEVICE_H

#define DEVICE_NAME "iPad1,1"
#define DEVICE_BUILD "9B206"
#define DEVICE_IOS "5.1.1"
#define DEVICE_BOARD "K48AP"
/* The dock connector's serial pins reach the iAP UART; iapd, which owns it,
 * is in the disable list. */
#define CONSOLE_TTY "/dev/tty.iap"
#define CONSOLE_BAUD 9600
#define DISABLE_LIST "/usr/share/ipad-bootloader/disable.list"
#define SYSTEM_DAEMONS "/System/Library/LaunchDaemons/"
/* ipad-hold's port: bound to 127.0.0.1, which a computer reaches only over the USB cable
 * (usbmux connections arrive from there), never over Wi-Fi. */
#define HOLD_PORT 6150
/* Tried in this order when the configuration names no helper. */
#define HELPERS {"/usr/libexec/ipad-bootloader-helper", "/usr/libexec/nerves-ipad1-helper", \
                 "/usr/libexec/k48ap-buildroot-helper"}

/* ptpd, whose USB interface fastboot takes */
#define PTPD_PLIST SYSTEM_DAEMONS "com.apple.usbptpd.plist"

/* The helper that starts a payload file and reads and writes partitions, whatever the configuration names. */
#define RAM_HELPER "/usr/libexec/ipad-bootloader-helper"

/* Other launchers, each starting the system it knows in a partition that is not ext4: the
 * partition's name, the program (its "boot" and "request" commands), the menu's title.
 * When the program is installed, that partition is a system the menu offers. */
#define LAUNCHERS {{"Nerves", "/usr/libexec/nerves-ipad1-helper", "Nerves"}}

/* The launcher (ios/launcher/helper.c): the loader that starts the staged payload, and the
 * largest payload it stages. k48ap-hold puts iOS to sleep; the wake runs the stub, then iBSS
 * and iBEC (display on), which jump to the payload. */
#define LOADER_DIR "/usr/local/ipad-bootloader"
#define LOADER_NAME "k48ap-hold"
#define LOADER_ARGS(PAYLOAD) {LOADER_DIR "/k48ap-hold", "boot", LOADER_DIR "/stub.bin", LOADER_DIR "/ibec.bin", \
                              PAYLOAD, LOADER_DIR "/ibss.bin", 0}
#define PAYLOAD_MAX 0x800000u /* k48ap-hold's PAYLOAD_STAGE_MAX */

#endif
