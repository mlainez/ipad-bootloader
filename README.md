# ipad-bootloader

> [!WARNING]
> **Under development. Use at your own risk.**
>
> This has been tested on two devices only: iPad 1 (`iPad1,1`, K48AP) on iOS 5.1.1
> (9B206), jailbroken with Absinthe, with the Micron NAND that `devices/ipad1_1` describes.
> The tools refuse anything else, but even on the same model nothing is guaranteed.
>
> It rewrites the iPad's partition table, resizes iOS's Data partition, and writes raw
> flash. A bug, a power cut or a different flash can lose your data or leave the iPad in
> need of a full iTunes restore, which erases it. Back up anything you keep on the iPad
> first, and only use a device you can afford to lose. No warranty (see [LICENSE](LICENSE)).

Turns a jailbroken iPad into a Linux machine whose iOS is its bootloader. At power-on iOS
starts without its home screen, finds the Linux systems on the flash, shows a countdown (or a
menu, when there are several) and starts one. Every Linux restart comes back through Apple's
boot ROM and iOS, and so into Linux again. iOS stays the way back: the Home button during the
countdown keeps it up, with SSH over the USB cable and a root shell on the dock UART.

This repository holds the bootloader, the installer, and the tools that partition the flash
and write Linux systems into it over USB. It does not hold Linux: any system that follows
[docs/IMAGES.md](docs/IMAGES.md) boots.

| Device | iOS | Status |
|---|---|---|
| iPad 1 (`iPad1,1`, K48AP) | 5.1.1 (9B206), Absinthe | tested on two devices ([devices/ipad1_1](devices/ipad1_1)) |
| iPad 2 Wi-Fi (`iPad2,1`, K93AP) | 9.3.5 (13G36) | to port ([devices/ipad2_1](devices/ipad2_1/README.md)) |

## What you need

- A supported iPad on the iOS version in the table, jailbroken (Absinthe 2 for iOS 5.1.1), with
  **OpenSSH** and **OpenSSL** installed from Cydia. Wi-Fi is not needed for ipad-bootloader.
- A computer running Linux or macOS with Python 3, `ssh`, `openssl`, `git` and usbmuxd (macOS
  has it; on Linux, the `usbmuxd` package), 1 GB of free disk space, and the iPad's USB cable.
  Optional: `fastboot` (the android-tools or fastboot package).
- About 1 GiB free in iOS's storage, plus 1 GiB that iOS keeps.
- A Linux system for the iPad, one of:
  - **Nerves**: [nerves_system_ipad1_1](https://github.com/Spin42/nerves_system_ipad1_1), see
    [Install with Nerves](#install-with-nerves);
  - **any other**: an ext4 image with `/boot/payload.bin`, which `scripts/make-image` makes from
    a build's output (docs/IMAGES.md).

## Install

Connect the iPad with its cable, unlock it, leave it on its home screen, then:

```sh
git clone https://github.com/mlainez/ipad-bootloader
cd ipad-bootloader
./install --image system.ext4      # a system of your own; with Nerves, see below
```

`--ipsw FILE` uses Apple's restore image (760 MB) if you have it; otherwise step 3 downloads it.

The installer talks to the iPad over the cable (usbmux) and goes step by step. Every step
checks first and reports what it found. Anything that changes the iPad is described and asked
for, then verified. Run it again at any time: it starts from the checks and skips what is
done.

1. **Connect and check:** the model and iOS build (anything but a supported device stops
   here), the flash (anything but the supported NAND stops here, before a single write), the
   battery (at least 50 %, or on a charger), free space. It offers to let this computer log
   in with its own key, to give sshd an ed25519 host key (current SSH clients refuse iOS 5's
   SHA-1 ones), and to change the jailbreak's default root password.
2. **Recovery data:** the partition table and LwVM header, saved on this computer
   (`~/.local/share/ipad-bootloader/UDID/`), and whether Apple still signs the iOS version, so
   that an iTunes restore can return to stock. Back up the iPad with iTunes first.
3. **Apple's boot files:** the restore image from Apple's server (or `--ipsw`), checked. The
   iBSS and iBEC the boot needs are derived from it on this computer and checked against
   `devices/<device>/bootchain/expected.txt`. They are Apple's code: they stay on this
   computer and the iPad, never in this repository.
4. **The Linux partition:** taken from the end of iOS's Data partition, out of its free
   space, without touching its files. Planned and checked on the iPad, then written, then the
   iPad restarts and the result is checked (see [Partitions](#partitions)). When the flash
   already holds other partitions, such as Nerves', it offers to use those instead.
5. **The launcher:** the `ipad-bootloader` package, built here (`scripts/build`) with Apple's
   files from step 3, installed with dpkg. It changes nothing at boot yet.
6. **The Linux system:** `--image FILE` written into the Linux partition, read back, and
   checked by the launcher (it must find a payload it can start). Without `--image`, a system
   that is already there and can start is used as it is.
7. **Trial boot:** Linux starts once from the normal iOS; you confirm it came up, then
   restart into iOS.
8. **Bootloader mode:** iOS starts headless from the next restart, and Linux starts by
   itself.

The iPad's root password is `alpine` after a jailbreak; ssh asks for it once, before step 1 can
install a key.

### Install with Nerves

Nerves brings its own partition and launcher; ipad-bootloader then starts it at power-on.

1. **Install Nerves** from normal iOS, as the
   [nerves_system_ipad1_1 README](https://github.com/Spin42/nerves_system_ipad1_1#getting-started)
   says: `mix firmware`, `mix ipad1.prepare`, `mix ipad1.install`. It makes the 1 GiB `Nerves`
   partition. This part reaches iOS over Wi-Fi.
2. **Check that it starts:** tap the Nerves icon, wait for Nerves, then restart into iOS.
3. **Install ipad-bootloader:** `./install`, without `--image`. In step 4 answer yes to "Use what is
   there"; step 6 then reports `Nerves, in partition 3, can start`.

From then on the iPad starts Nerves by itself, and `mix upload` restarts into the new firmware.

## At boot

About 55 s after power-on the screen shows one of:

| The flash holds | The screen |
|---|---|
| no partition with a system to start | **Nothing to boot**, with what each ext partition lacks; iOS stays up |
| one system | the **Autoboot** countdown (5 s), then that system |
| several systems | **Choose a system**: tap one; the countdown starts the one started last |

| Choose a system | Autoboot | Starting | Stopped | Nothing to boot | Fastboot |
|---|---|---|---|---|---|
| <img src="docs/screens/1-menu.png" width="150" alt="Choose a system: Nerves and Buildroot, with a countdown"> | <img src="docs/screens/2-countdown.png" width="150" alt="The autoboot countdown"> | <img src="docs/screens/3-starting.png" width="150" alt="Starting Linux"> | <img src="docs/screens/4-stopped.png" width="150" alt="Autoboot stopped: shell over USB or boot Linux"> | <img src="docs/screens/5-nothing.png" width="150" alt="Nothing to boot, with what each partition lacks"> | <img src="docs/screens/6-fastboot.png" width="150" alt="Fastboot: the partitions, and what each allows"> |

`scripts/screenshots` draws them from `common/screen.c`, as the iPad does.

Stopping in iOS:

- **Home** during the countdown or the menu;
- **`scripts/ipad-hold`** on a computer connected by USB, run before power-on: it waits for
  the countdown and stops it. It works only over the cable, never over Wi-Fi;
- **three quick returns** from Linux in a row (sooner than 3 minutes): iOS stays up instead of
  looping, unless Linux says it restarted on purpose (docs/IMAGES.md); `ipad-boot reset`
  clears the count;
- **from Linux**, a reboot with a `bootloader` request in `/boot/next` (docs/IMAGES.md).

In iOS:

```sh
scripts/ipad-ssh                   # a root shell over the USB cable; a command may follow
scripts/ipad-log                   # the end of the bootloader's logs and its status
scripts/ipad-ssh ipad-boot status  # configuration, state, why iOS is up
scripts/ipad-ssh ipad-boot systems # the systems it finds: partition, status, label
scripts/ipad-ssh ipad-boot boot 4  # start the system in partition 4 now
scripts/ipad-ssh ipad-boot reboot bootloader   # restart iOS and stay in it once
```

The bootloader also logs to syslog (`idevicesyslog` shows it on a paired computer). The dock
connector's UART (`/dev/tty.iap`, 9600 8N1) gives a root shell, without a password, while iOS
is up in bootloader mode.

`ipad-boot disable` brings the home screen back now and from the next restart;
`ipad-boot enable` turns bootloader mode on again. Removing the package
(`dpkg -r local.ipad-bootloader.ipad1`) does the same as disable.

## Fastboot

In iOS the iPad is a fastboot device on its USB cable: the standard `fastboot` program finds it,
with nothing of this project on the computer.

```sh
fastboot devices
fastboot getvar all                     # versions, battery, partitions and which can be written
fastboot reboot bootloader              # restart into fastboot mode
fastboot flash Nerves nerves.img        # an image into a Linux partition
fastboot fetch Nerves nerves.img        # a partition into a file
fastboot erase Nerves
fastboot boot payload.bin               # start a kernel from RAM, once
fastboot boot zImage-dtb initramfs.gz   # a zImage with its device tree appended
fastboot continue                       # start the installed Linux
fastboot oem boot Nerves                # start a system by its partition's name or number
fastboot oem shell                      # end fastboot mode: SSH is on again
fastboot oem help                       # systems, partitions, status, reset, poweroff
```

Partition names are taken in any case. `devices` and `getvar` only look: they work during the
countdown and do not stop it. A command that reads, writes or starts something does, and puts the
iPad in fastboot mode, which shows what fastboot does. `continue` starts what the countdown would:
the system started last, or else the first. Linux is no fastboot device: restart it into the
bootloader first.

In fastboot mode SSH is off, over USB and Wi-Fi, until the next restart. `fastboot oem shell` or
`scripts/ipad-hold` ends it: the iPad shows **Stopped** and `scripts/ipad-ssh` works again. The
Home button during the countdown goes straight there.

`flash` and `erase` take only Linux partitions. System and Data are iOS's own and always refused,
as is a partition that is mounted, or an image larger than the partition (its size is on the screen
and in `getvar all`). Each piece written is read back. An image is written as it is:
fastboot does not check that a system in it can start (`./flash` does, for an ext4 one). A
partition iOS has mounted changes while it is read, so its dump may not be consistent.

`boot` writes no partition, and the next restart starts the installed system again. The kernel,
its device tree and the initramfs take at most 8 MiB together. What the kernel itself does to the
flash is up to it: test with a system that runs from its initramfs.

Each command runs an `ipad-boot` command (`ram`, `dump`, `flash`, `erase`, `partitions`, `reboot`,
`boot`), which work over `scripts/ipad-ssh` too.

On Linux, `fastboot devices` shows `no permissions` when your user may not open the iPad. Add a
udev rule, then reconnect the cable:

```sh
echo 'SUBSYSTEM=="usb", ATTR{idVendor}=="05ac", ATTR{idProduct}=="129a", TAG+="uaccess"' |
    sudo tee /etc/udev/rules.d/70-ipad-fastboot.rules
sudo udevadm control --reload
```

## When something goes wrong

- **`./install` stops:** it says why and changes nothing further. Fix that and run it again.
- **"no iPad on USB":** usbmuxd must be running, and the iPad must be in iOS.
- **Linux does not start or hangs:** hold Home and Sleep for 10 seconds, then press Home during the
  countdown. `scripts/ipad-log` shows what happened. After three failed starts iOS stays up.
- **The Apple logo stays for more than two minutes:** hold Home and Sleep for 10 seconds; the next
  start is normal.
- **The screen stays black instead of starting Linux:** press Home once. iOS sleeps for a moment
  during the handover, and very rarely its timed wake does not come; Home wakes it, and Linux starts.
- **SSH is refused:** the iPad is in fastboot mode; run `fastboot oem shell`.
- **Back to a normal iPad:** `scripts/ipad-ssh ipad-boot disable`, then restart. Removing the
  package does the same: `scripts/ipad-ssh dpkg -r local.ipad-bootloader.ipad1`. `./partition
  remove NAME` gives a Linux partition's space back to iOS.

## Partitions

Each Linux system lives in a partition of its own; the installer makes the first, named
`Linux`. `./partition` lists, adds and removes them, over the cable:

```sh
./partition list                   # the table, what each partition holds, the free ranges
./partition add Debian 2048        # a new partition of 2048 MiB
./partition remove Debian          # it and everything in it
./partition remove Debian --keep-free   # leave its range free instead of giving it to Data
./partition grow-data              # Data's filesystem to the size of its partition
./flash --partition Debian debian.ext4  # write a system into it
```

A new partition comes from a free range when one is large enough, otherwise from the end of
Data, which always keeps 1 GiB free. A removed partition's range goes back to Data when it is
next to Data (`grow-data` then grows its filesystem, which `./partition remove` offers), or
stays free for the next `add`. Sizes are whole LwVM chunks (16 MiB on the iPad 1); the table
holds 12 partitions at most.

How a change is made safe:

- **System and Data are iOS's.** System is never changed; Data only shrinks out of its free
  space or grows; neither is ever removed.
- **Planned, then checked independently.** `ipad-partition` (on the iPad) computes the new
  table, then a separate check compares it with the current one: every entry not meant to
  change is byte-identical, and the new one is whole chunks where the plan says. Nothing is
  written unless both agree.
- **Asked for.** The plan is shown first. Removing asks you to type the partition's name and
  is refused while the partition is mounted or open.
- **Saved first.** The table sectors and the LwVM header are saved on this computer before
  every write (`~/.local/share/ipad-bootloader/UDID/gpt-*.bin`, `lwvm-*.bin`).
- **Written in order and read back.** The backup entries, the backup header, the primary
  header, then the primary entries, each one compared before it is written and read back
  after. A lock stops two runs at once.
- **One change per restart.** iOS sees a new table only after a restart, so the tool refuses
  further changes until then. It restarts the iPad and checks the result against the plan.
- **Numbers shift.** Removing a partition renumbers the ones after it; the tool says which.

## Build

Building needs an Ubuntu (or Debian) environment with clang, cctools' `ld64`, `ldid`, and
`arm-linux-gnueabihf-gcc` for the bare-metal parts; on another distribution, a distrobox does
it. Name the iOS linker and ldid in a git-ignored `local.conf`:

```
IOS_LD=/path/to/cctools/bin/arm-apple-darwin11-ld
LDID=/path/to/ldid
```

```sh
scripts/build-ios ipad1_1          # rebuild prebuilt/ipad1_1 from the sources
scripts/build APPLE_DIR ipad1_1    # the .deb, with Apple's files from APPLE_DIR
scripts/test                       # every check, for every device
scripts/make-image IMAGES system.ext4   # a Linux system from a build's output/images
scripts/make-payload ZIMAGE DTB [INITRAMFS] payload.bin
scripts/screenshots               # docs/screens/*.png from the screen code
```

`prebuilt/<device>/` holds the iOS programs built from this repository's sources, with a
digest of those sources: `scripts/test` fails when it is stale, and rebuilds and compares
the bytes when the toolchain is there. The installer uses `prebuilt/`, so installing needs no
toolchain.

## Layout

| Path | |
|---|---|
| `install`, `partition`, `flash` | the computer-side tools |
| `host/ipadkit/` | their Python package: steps, the device descriptions, usbmux, SSH |
| `common/` | `ipad-boot`: daemon, screens, touch, CLI; the boot decisions |
| `ios/launcher/` | the helper: finds ext4 systems, checks and stages payloads |
| `ios/partition/` | `ipad-partition` and its table planner, with host tests |
| `devices/<device>/` | what one model needs: `device.conf`, `device.h`, the loader, the trampoline, the boot chain, the daemons to disable, the package scripts |
| `docs/` | [DESIGN.md](docs/DESIGN.md) (how it works), [IMAGES.md](docs/IMAGES.md) (Linux systems) |

Adding a device: [devices/README.md](devices/README.md).

## Safety

- The jailbreak's untether, sshd, Wi-Fi, configd, lockdownd, powerd, notifyd, syslogd,
  keybagd and mDNSResponder are never disabled; `scripts/test` and `ipad-boot` refuse them in the
  disable list. ptpd (photo import) only gives its USB interface to fastboot.
- Services are disabled through launchd's overrides database (`launchctl unload -w`), never
  by moving Apple's plists.
- The package and every tool refuse any device and iOS build but the supported ones, and any
  flash but the measured one.
- If iOS itself stops coming up, DFU and limera1n still reach the iPad 1, and iOS 5.1.1 can be
  restored with iTunes, which erases it.

## License

GPL-2.0-only; see [LICENSE](LICENSE). The build conventions, `ios/lib/start.s` and
`scripts/make-package.py` come from nerves_system_ipad1_1.
