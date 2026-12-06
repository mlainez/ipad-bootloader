# ipad-bootloader

Jailbroken iOS as a headless boot loader for Linux on old iPads. This
repository has the iPad 1 part: an `iPad1,1` (K48AP) on iOS 5.1.1 (9B206),
untethered by Absinthe, with a Linux launcher installed
([nerves_system_ipad1_1](../nerves_system_ipad1_1) or the Buildroot launcher,
packages `local.nerves.ipad1` / `local.ipad1.buildroot`).

With the package installed, the iPad powers on into iOS without its user
interface (no SpringBoard, Bluetooth, media or location services), shows an
autoboot countdown on the screen, then starts Linux through the launcher's helper
(`<helper> boot`): the same flash checks, slot choice and `k48ap-hold` as
when tapping the launcher's icon. Every Linux restart comes back through
Apple's boot ROM and iOS, and so into Linux again.

The Home button during the countdown, or `scripts/ipad-hold` on a computer
connected by USB, stops the autoboot. iOS then stays reachable in bootloader
mode: SSH over the USB cable (`scripts/ipad-ssh`) or Wi-Fi, and a root shell
on the dock connector's UART.

## Install

What you need:

- an `iPad1,1` on iOS 5.1.1 (9B206), jailbroken (Absinthe), with OpenSSH
  installed from Cydia;
- a computer running Linux or macOS with Python 3, OpenSSH and usbmuxd
  (macOS has it; on Linux, the `usbmuxd` package), and the iPad's USB cable.

Wi-Fi is not needed. Then, from a clone of this repository:

```sh
./install            # or ./install --ipsw FILE, with Apple's restore image
```

The installer talks to the iPad over the cable (usbmux) and goes step by
step. Every step checks first and reports what it found; anything that
changes the iPad is described and asked for, then verified. It can be run
again at any time: it starts from the checks and resumes where it stopped.

1. **Connect and check**: the model and iOS build, the flash (anything but
   the supported Micron NAND stops here, before a single write), the
   battery, free space. It offers to let this computer log in with its own
   key, to give sshd an ed25519 host key (current SSH clients refuse iOS
   5's own SHA-1 ones), and to change the jailbreak's default root password.
2. **Recovery data**: the partition table and LwVM header, saved on this
   computer (`~/.local/share/ipad-bootloader/UDID/`); whether Apple still
   signs iOS 5.1.1, so that an iTunes restore can return to stock; and a
   reminder to back up the iPad first.
3. **Apple's boot files**: the iOS 5.1.1 restore image from Apple's server
   (or `--ipsw`), checked, and the iBSS and iBEC the boot needs, patched on
   this computer and checked against `ios/bootchain/expected.txt`. They are
   Apple's code: they stay on this computer and the iPad.
4. Make the Linux partition (to come).
5. Install the launcher (to come).
6. Trial boot of Linux (to come).
7. Turn iOS into the bootloader (to come).

## What it does at boot

`/usr/libexec/ipad-boot daemon` runs once at boot (`local.ipad-bootloader`
LaunchDaemon) and logs to `/var/log/ipad-bootloader.log`:

1. reads `/etc/ipad-bootloader.conf`; does nothing when `enabled` is not
   `yes`;
2. counts the previous automatic start as failed when iOS came back sooner
   than `min_uptime` seconds (default 180) after it;
3. asks the helper for a one-shot request (`<helper> request`): `bootloader`
   keeps iOS up once; this is how Linux reboots "to the bootloader";
4. after `max_failures` failed starts in a row (default 3), keeps iOS up
   instead of looping;
5. otherwise counts down on the screen (`window`, default 5 s) and starts
   Linux, unless the Home button, `ipad-hold` or `ipad-boot stop` stops it.

When iOS stays up, `/var/run/ipad-boot.status` says why. See
[docs/DESIGN.md](docs/DESIGN.md).

## Build and install

```
scripts/build                  # build/ipad-bootloader-ipad1_<version>_iphoneos-arm.deb
scripts/install root@IPAD      # over SSH; needs a launcher package installed
scripts/test                   # host tests
```

`scripts/build` packages `prebuilt/ipad-boot`. It rebuilds it
(`scripts/build-ios`) when its sources changed, which needs the iOS
toolchain named in a git-ignored `local.conf`:

```
IOS_LD=/path/to/cctools/bin/arm-apple-darwin11-ld
LDID=/path/to/ldid
```

Installing stops SpringBoard and the other services of
[ipad1/disable.list](ipad1/disable.list) at once (the screen freezes or goes
dark; SSH stays) and starts the serial console. From the next restart the
iPad starts Linux by itself. Install over SSH, not from Cydia: Cydia stops
with SpringBoard.

## Getting back to iOS

- **The autoboot countdown**: about 55 s after power-on the screen shows
  "Autoboot" with a progress bar for `window` seconds (5 by default; set it
  in `/etc/ipad-bootloader.conf`). Press **Home** during it to stay in iOS
  for this boot.
- **ipad-hold, over USB**: run `scripts/ipad-hold` on a computer, then
  connect the iPad by USB or power it on. It waits for the countdown and
  stops it, then exits. It reaches the iPad only over the cable (usbmux):
  the iPad's side listens on 127.0.0.1 alone, so nothing on Wi-Fi can stop
  a boot. `ipad-boot stop` during the countdown (serial console or SSH) does
  the same.
- **Failures**: three quick returns from Linux in a row keep iOS up by
  themselves; `ipad-boot reset` clears the count.
- **From Linux**: a reboot with a `bootloader` request keeps iOS up once
  (needs a helper with the `request` command; see docs/DESIGN.md).
- **For good**: `ipad-boot disable` brings SpringBoard and the other services
  back now and keeps them from the next restart; `ipad-boot enable` turns
  bootloader mode on again. `dpkg -r local.ipad-bootloader.ipad1` does the
  same as disable and removes the package.
- **Serial console**: a root shell on the dock connector's UART
  (`/dev/tty.iap`) at 9600 baud, 8N1, no flow control, from a UART adapter
  on the dock's serial pins. The first characters after the
  adapter is connected can be lost: press Enter. It runs in bootloader mode
  only, since iapd, which owns that UART, is disabled with it. Anyone with
  the dock connector gets a root shell without a password.
- **SSH over the USB cable**: `scripts/ipad-ssh` (a command may follow).
  No Wi-Fi and no pairing needed: iOS tunnels TCP over its USB connection
  (usbmux), and the computer needs usbmuxd (built into macOS; on Linux the
  `usbmuxd` package). `ipad-ssh` is `ssh` with
  `-o ProxyCommand="scripts/usbmux-connect 22"`; with libimobiledevice's
  `iproxy` instead: `iproxy 2222 22`, then
  `ssh -p 2222 root@localhost`. The password is the jailbreak's root
  password (`alpine` unless it was changed: change it with `passwd`).
  The package gives sshd an ed25519 host key, since current SSH clients
  refuse iOS 5's own RSA and DSA keys (SHA-1).
- **SSH over Wi-Fi**: on the networks iOS already knows.

`ipad-boot status` shows the configuration, the state, the current mode and
the end of the log; `ipad-boot boot` starts Linux now and resets the failure
count.

## Safety

- The Absinthe untether (`com.apple.absinthed.K48.plist`, `jb.plist`) is
  never touched, nor sshd, Wi-Fi, configd, lockdownd, powerd, notifyd,
  syslogd, keybagd or mDNSResponder: `scripts/test` and `ipad-boot` itself
  refuse them in the disable list.
- Services are disabled through launchd's overrides database
  (`launchctl unload -w`), never by moving Apple's plists; `launchctl load -w`
  reverses each one.
- The package refuses any device but an iPad1,1 on 9B206.
- If iOS itself stops coming up, DFU and limera1n still reach the device and
  iOS 5.1.1 can be restored.

## License

GPL-2.0-only; see [LICENSE](LICENSE). The build conventions, `ios/lib/start.s`
and `scripts/make-package.py` come from nerves_system_ipad1_1.
