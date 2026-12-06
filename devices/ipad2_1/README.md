# iPad 2 Wi-Fi (iPad2,1, K93AP): to port

Not supported yet: this directory has no `device.conf`, so the installer refuses the
device. What is known, and what a port needs (devices/README.md, "Adding a device").

## The device

- `iPad2,1` (K93AP), Apple A5 (S5L8940X), 512 MiB of RAM, iOS 9.3.5 (13G36).
- Jailbreak: Carbon/EverPwnage, untethered by iOCaste (`com.staturnz.iocaste`); Apple's
  `com.apple.SpringBoard.plist` lives in `/Library/LaunchDaemons` there.
- About 120 launchd jobs at runtime; iOS 9's userspace watchdog (watchdogd) may restart
  the iPad when backboardd does not check in, so the disable list has to be established
  with that in mind.
- usbmux is there in the default USB configuration: the hold port, SSH over USB and
  `./flash` work the same way as on the iPad 1.
- Recovery: checkm8 (with an OTG adapter or a Raspberry Pi Pico), iOS 9.3.5 still signed.

## The pieces to write here

| Piece | iPad 1 | iPad 2 |
|---|---|---|
| loader | `k48ap-hold`: iOS sleeps, the wake runs the stub, iBSS, iBEC | kloader loads a patched iBEC from the running iOS (buildroot-apple `board/ipad2/ios`) |
| Apple files | iBSS and iBEC from 9B206 | iBEC from 13G36 (`patch-ibec-upgrade.py`, `img3pack.py` in buildroot-apple) |
| trampoline | 4 KiB at 0x40000000 | buildroot-apple `board/ipad2/boot/loader` (`linux_boot.c`, its own start) |
| flash | Micron raw NAND, VSVFL/YAFTL | PPN NAND (ipad2 project, `docs/NAND-*.md`, `docs/PPN-*.md`) |
| console | `/dev/tty.iap` via iapd | to measure |
| touch | Z2 on SPI, works headless | Z2F13; to check headless (backboardd owns HID on iOS 9) |

The shared programs are built for armv7 with iOS 5 as the minimum, which iOS 9 runs; the
HID and framebuffer calls ipad-boot uses (IOHIDEventSystem, IOMobileFramebuffer) changed
owners on iOS 6 and later (backboardd), and need checking on the device.

## Sources

- `../ipad2` (this machine): `docs/IPAD2-IOS-REDUCTION-PLAN.md`,
  `docs/USB-BOOT-STOP-FEASIBILITY.md`, the NAND/PPN findings.
- buildroot-apple `buildroot-external/board/ipad2`: the kloader launcher, bootchain and
  boot loader in use today.
