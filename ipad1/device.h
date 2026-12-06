/* SPDX-License-Identifier: GPL-2.0-only */
/* The iPad1,1 (K48AP) on iOS 5.1.1 (9B206). */
#ifndef DEVICE_H
#define DEVICE_H

#define DEVICE_NAME "iPad1,1"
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
#define HELPERS {"/usr/libexec/nerves-ipad1-helper", "/usr/libexec/k48ap-buildroot-helper"}

#endif
