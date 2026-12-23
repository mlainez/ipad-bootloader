# SPDX-License-Identifier: GPL-2.0-only
"""ipadkit: the computer's side of ipad-bootloader (Python 3, standard library only).

usbmux    the iPad's own TCP-over-USB, through usbmuxd
session   SSH to the iPad's iOS over USB
ui        the installer's questions and reports
gpt       the partition table iOS presents on /dev/rdisk0s1
flash     the supported flash, checked against what iOS reports
device    the supported devices (devices/*/device.conf)
ipsw      Apple's restore image and the boot files derived from it
payload   the kernel, device tree and initramfs as one file the loader starts
fastboot  the fastboot protocol, each command run by ipad-boot
state     what the installer has done, per iPad, on this computer
steps     the installer's steps
"""
import os

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
