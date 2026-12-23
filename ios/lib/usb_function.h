/* SPDX-License-Identifier: GPL-2.0-only */
/* A fastboot interface on iOS's USB device, in the place of the one ptpd provides. */
#ifndef USB_FUNCTION_H
#define USB_FUNCTION_H

typedef __SIZE_TYPE__ size_t;

/* The interface, registered: 0; else the step that failed, named, with its IOReturn in *CODE. */
const char *usb_function_open(int *code);
/* One transfer from the computer, at most SIZE bytes of it kept: its length, or -1. */
long usb_function_read(void *p, size_t size);
/* All of it to the computer: 0, or -1. */
int usb_function_write(const void *p, size_t size);

#endif
