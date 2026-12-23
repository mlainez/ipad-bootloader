# Design

## Pieces

| Path on the iPad | From | Role |
|---|---|---|
| `/usr/libexec/ipad-boot`, `/usr/bin/ipad-boot` (link) | `common/ipad-boot.c`, `common/bootlogic.c` | daemon, console and CLI |
| `/Library/LaunchDaemons/local.ipad-bootloader.plist` | `devices/ipad1_1/` | `ipad-boot daemon` once at boot (RunAtLoad, not KeepAlive) |
| `/Library/LaunchDaemons/local.ipad-bootloader.console.plist` | `devices/ipad1_1/` | `ipad-boot console`, KeepAlive, throttled to 10 s |
| `/Library/LaunchDaemons/local.ipad-bootloader.fastboot.plist` | `devices/ipad1_1/` | `ipad-boot fastboot`, KeepAlive; Disabled until `ipad-boot enable` |
| `/etc/ipad-bootloader.conf` | `devices/ipad1_1/ipad-bootloader.conf` | configuration (conffile) |
| `/usr/share/ipad-bootloader/disable.list` | `devices/ipad1_1/disable.list` |
| `/usr/libexec/ipad-bootloader-helper` | `ios/launcher/` | finds the ext4 systems, checks and stages a payload, runs the loader |
| `/usr/local/ipad-bootloader/` | `devices/ipad1_1/`, Apple's files | the loader (`k48ap-hold`), the stub, iBSS and iBEC |
| `/var/db/ipad-bootloader/system` | written | the partition number of the system started last | launchd jobs that bootloader mode disables |
| `/var/db/ipad-bootloader/state` | written | failure count, last automatic start, used request token |
| `/var/run/ipad-boot.status` | written | current mode and reason |
| `/var/run/ipad-boot.stop` | `ipad-boot stop` | stops the autoboot countdown: bootloader mode |
| `/var/log/ipad-bootloader.log` | written | timestamped lines (UTC), appended |

`common/` and `ios/` hold what does not depend on the iPad model;
`devices/<device>/device.h` names the console device, the disable list, the
helpers to look for, the loader and its arguments, and `device.conf` what the
computer side needs (model, build, package, files). A new model adds a
directory beside `devices/ipad1_1` (devices/README.md).

## Configuration

`/etc/ipad-bootloader.conf`, `key=value` per line, blanks around both
trimmed, `#` comments; unknown keys, lines without `=` and values that do not
parse are ignored and the key keeps its default.

| Key | Default | |
|---|---|---|
| `enabled` | no (`yes` as shipped) | only `yes` enables |
| `helper` | none | absolute path; none means bootloader mode |
| `window` | 5 | seconds, at most 3600 |
| `min_uptime` | 180 | seconds |
| `max_failures` | 3 | at least 1 |

The file is shipped with an empty `helper=`; `ipad-boot enable` (run by the
first installation) sets the first present of
`/usr/libexec/ipad-bootloader-helper` (the package's own), then the older
launchers' `/usr/libexec/nerves-ipad1-helper` and
`/usr/libexec/k48ap-buildroot-helper`.
Since the shipped file does not change between versions, dpkg keeps the
edited one on upgrades without asking.

## State and the failure counter

`/var/db/ipad-bootloader/state` holds `failures`, `last_start` (epoch seconds
of the last automatic start, when one is pending evaluation) and
`used_token`. It is rewritten through a temporary file, fsync and rename,
then `sync()`: the helper puts iOS to sleep right after.

At each boot, a pending `last_start` is evaluated and cleared: iOS back less
than `min_uptime` seconds later (or earlier than it: the clock went back)
counts one failure; later resets the count. A start whose helper returns an
error also counts one, at once. Any request resets the count: Linux ran to
leave it. `ipad-boot boot` and `ipad-boot reset` set
it to 0.

## One-shot requests ("reboot to bootloader")

Every reset goes through the boot ROM and iOS, so Linux leaves a request
that the daemon reads before anything else. It runs `<helper> request` and
reads the first line of its standard output:

| Output | Meaning |
|---|---|
| empty | no request |
| `bootloader` | bootloader mode, once (the helper clears the request) |
| `poweroff` | iOS shuts down (`/sbin/halt`), once; a TOKEN may follow, as for `bootloader` |
| `ok` | Linux ran and restarted on purpose: starts as without a request, but the last start is not counted as failed; a TOKEN may follow |
| `bootloader TOKEN` | bootloader mode once per TOKEN ([A-Za-z0-9._-], at most 64): for a request iOS cannot clear, such as a file on Linux's ext4 |
| anything else | logged, ignored |

`ipad-boot reboot bootloader` leaves the same line in `/var/db/ipad-bootloader/next`, which the
daemon reads and deletes before it asks the helper.

A TOKEN equal to `used_token` is ignored; a new one is recorded there. Exit
status 64 (the launchers' "unknown command") means the helper has no
requests; any other non-zero status is logged and ignored.

The sources are `ipad_boot_next=bootloader` in the Nerves firmware
environment (nerves_system_ipad1_1's helper, which clears it) and
`/boot/next` (`bootloader <random token>`) on the Buildroot ext4
(buildroot-apple's iPad 1 helper, through its ext4 reader).

## Systems and the menu

`ipad-bootloader-helper systems` reads every partition after Data
(`/dev/rdisk0s1sN`, N ≥ 3) and prints one line per partition:
`system N STATUS PARTITION LABEL DETAIL`, tab-separated. STATUS is `ok` (an
ext4 with a `/boot/payload.bin` that passes the checks), `empty` (an ext4
without one), `bad` (a payload that fails them), `unreadable` (an ext file
system it cannot read, such as a journal that needs recovery) or `other` (no
ext file system). `check N` and `boot N` act on partition N;
without N they take `Linux` when it is bootable, else the first bootable one.
The helper exits 78 when nothing is bootable.

`ipad-boot` reads that list before the countdown. With no bootable system it
shows **Nothing to boot**, the lines' details, and stays up. With one it counts
down to it. With several it shows a menu of at most four rows (the volume
label, then the partition): a tap on a row starts that system, and the
countdown starts the one in `/var/db/ipad-bootloader/system`, else the first.

Systems with launchers of their own count too. `LAUNCHERS` in `device.h`
names, per launcher, its partition, its program and its title (on the iPad 1:
`Nerves`, `/usr/libexec/nerves-ipad1-helper`). When that program is installed,
an `other` partition of that name is a system the menu offers, started with the
launcher's own `boot`; its `request` is asked for one-shot requests too, after
the helper's.

Touch comes from the same HID event system as the Home button: digitizer
events (type 11) carry one child per finger, with X and Y (fields 0xB0000 and
0xB0001) normalised to the portrait screen, 0,0 at the top left. A tap counts
when the finger lifts inside a row.

Every log line also goes to syslog (`openlog("ipad-bootloader")`), which iOS
keeps in ASL. The kernel's message buffer cannot be written from userspace.

## The partition tool

`ipad-partition` (`ios/partition/`) changes the LwVM GPT on `/dev/rdisk0s1`:
4096-byte sectors, partitions in whole 16 MiB chunks, at most 12 entries,
in any order on disk but never overlapping.

- `status` prints the table, each partition's contents (`fs=N ext LABEL`,
  `hfs`, `empty`, `unknown`), the free ranges, Data's filesystem and the sizes
  an `add` can take.
- `add NAME MIB` takes a free range when one is large enough, else the end of
  Data, shrinking its HFS volume first (`fsctl HFSIOC_RESIZE_VOLUME`, out of its
  free space, keeping `RESERVE_MIB` free).
- `remove NAME` removes an entry; the later ones move up one place (and so one
  number). When the partition follows Data, Data's entry takes its range,
  unless `--keep-free`.
- `grow-data` grows Data's HFS volume to its entry, after such a removal.

Without `--yes` a command plans and prints `plan_*` lines; nothing is written.
Every plan (`gpt_plan.c`) goes through `gpt_plan_check()`, which knows only the
kind of change: the new table must read valid; the headers may differ only in
the entry count and CRCs; System must be identical; Data must keep its first
sector and may move its last only as the change allows; every other entry must
be byte-identical, apart from the shift a removal makes; the new entry must be
whole chunks where the plan says. `ios/partition/test` runs both on synthetic
tables, and feeds the check tampered plans, which it must refuse.

A write takes an exclusive lock (`/var/run/ipad-partition.lock`), re-reads the
four table sectors and compares them with what was planned from, then writes
the backup entries, the backup header, the primary header and the primary
entries, each read back. iOS keeps using the table it started with until a
restart, so after the first sector is written
`/var/db/ipad-partition.pending` records the boot time, and further changes
are refused (exit 17) until the iPad has restarted. Exit statuses: 12 a
request that is not possible; 13 and 15 the table not written (an `add` from
Data may already have shrunk Data's filesystem, which `grow-data` gives back);
14 a write that stopped part-way (the table saved on the computer restores
it); 17 another run holds the lock, or a change waits for a restart.

The computer side (`host/ipadkit/parts.py`, `./partition`, the installer's
step 4) saves the table sectors and the first 64 KiB of `/dev/rdisk0` before
each write, refuses to remove a partition that is mounted or open, asks for
the partition's name to be typed, restarts the iPad and checks the result.

## Fastboot

`ipad-boot fastboot` (`local.ipad-bootloader.fastboot`, kept alive) is a fastboot device in iOS.
iOS 5 lets a program provide one USB function of its configurations, "PTP": the program sets the
interface's class, creates its endpoints and moves the data (`ios/lib/usb_function.c`). ptpd does
so for photo import; here the interface is fastboot's (ff/42/03). USB comes up only when every
function of a configuration is registered, so one of the two must always run. When the interface
cannot be set up, or the program ended three times doing it, it starts ptpd instead and SSH over
the cable still works. `ipad-boot enable` hands the interface over, `disable` gives it back.

- A third endpoint, unused, keeps usbmuxd off the interface: it takes any vendor-specific
  interface with two endpoints for its own.
- The kernel keeps the registration until iOS restarts, so stopping the program does not
  disconnect USB, and a new one takes over.
- Photo software on the computer probes the iPad with PTP packets. They are answered with FAIL,
  and neither they nor `getvar` stop the countdown.

The daemon keeps bootloader mode in one of two forms. As a shell, SSH is on. In fastboot mode
`/var/run/ipad-boot.nossh` makes sshd's wrapper (one line added by postinst) turn new connections
away; the daemon removes it at each start. Unloading sshd's job instead cannot be undone before a
restart: launchd keeps port 22. A one-shot "bootloader"
request and fastboot commands other than `getvar` and the informational `oem` ones enter it;
`ipad-boot shell`, ipad-hold, or fastboot leaving USB end it, so that one of the two always works.
The programs meet in two files: `/var/run/ipad-boot.stop` (what was asked) and
`/var/run/ipad-boot.fastboot` (what fastboot does now).

`common/fastboot.c` is the protocol and knows neither USB nor iOS: the host tests run it behind
TCP with the standard `fastboot` program. Each command runs the `ipad-boot` command of its
purpose. A download is kept in memory, at most 32 MiB; fastboot sends a larger image in sparse
pieces, each written by its own `flash` (`ios/launcher/image.c`).

The helper writes a partition only on the supported flash, when it comes after System and Data,
is not mounted, and has the size iOS runs with (a table change waiting for a restart is refused).
A sparse image that would not fit is refused before anything is written.

`boot` accepts a payload.bin, a zImage with its device tree appended, or either in an Android
boot image (header 0 to 2; its RAM disk becomes the initramfs). It makes the payload on the iPad
and runs `ipad-boot ram`, which changes neither the failure count nor the system started last.

## Decision order

1. `enabled` is not `yes`: exit (status `disabled`).
2. Remove a stale stop file; evaluate the previous start; ask for a request;
   save the state.
3. A bootloader request, `failures >= max_failures`, or no helper: bootloader
   mode.
4. The autoboot countdown: the screen counts `window` seconds down on the
   clock, redrawn about twenty times a second; the stop file, the Home
   button and a connection from `ipad-hold` each mean bootloader mode.
5. Record `last_start`, run `<helper> boot`, log its exit status.

In bootloader mode iOS stays up, headless, with SSH and the serial console,
and the screen at a quarter of its brightness (the HID event system's
`DisplayBrightness`). At full brightness the iPad 1 draws more than a
computer's USB port gives and its battery drains (-372 mA measured); dimmed,
it charges (+75 mA);
the screen says why ("Autoboot stopped") and how to reach it, and the daemon
keeps answering `ipad-hold`.

## Headless iOS

`ipad-boot enable` runs `launchctl unload -w` on each job of the disable
list whose plist exists in `/System/Library/LaunchDaemons`: launchd stops it
and writes `<label> Disabled=true` into
`/private/var/db/launchd.db/com.apple.launchd/overrides.plist`, so it stays
off at the next boots. It loads the console job with `-w` and sets
`enabled=yes`. `ipad-boot disable` runs `launchctl load -w` on the same jobs
in reverse order (SpringBoard last), sets `enabled=no` and unloads the
console job with `-w`. Apple's plists are never moved or edited.

The list, measured on the iPad 1 as safe to stop: SpringBoard, BTServer,
CommCenter and CommCenterClassic, mediaserverd, mediaremoted, locationd,
imagent, apsd, iapd and aggregated, and thirteen jobs that only take processor
time from the bootloader at boot (iTunes Store and iCloud, media sync, app
installs, software updates, Internet sharing, backup, crash reports, the daily
job), and 31 more that iOS launches by itself (accounts, profiles, time,
printing, the accessory arbitrators). Jobs that only start on demand stay
enabled. ptpd is not in the list: fastboot takes its USB interface (Fastboot, above).
What stays: launchd, the Absinthe
untether, wifid, wifiFirmwareLoader, configd, notifyd, syslogd, powerd,
mDNSResponder, fseventsd, fairplayd, UserEventAgent, lockdownd, keybagd and
sshd. `label_protected()` refuses those names in the list at run time, and
`scripts/test` checks the list against them independently.

The overrides entries stay in launchd's database after the package is
removed, set back to enabled (and the console job's to disabled).

Without SpringBoard, nothing declares the boot complete to the power
manager, and iOS refuses every sleep request (`IOPMSleepSystem` returns
`kIOReturnNotPermitted`, 0xe00002e2): k48ap-hold could then never hand over
to Linux. Before it starts the helper, `ipad-boot` sets the property
`System Boot Complete` on `IOPMrootDomain`, as SpringBoard does at the end of
a normal boot. k48ap-hold itself retries a refused sleep a few times, then
takes its wake hook out again and exits with an error, so nothing it staged
can start on a later wake.

## SSH over USB

iOS tunnels TCP over its USB connection itself (usbmux, served by lockdownd,
which stays running): a computer with usbmuxd connects to any port of the
iPad over the cable, without pairing, and `scripts/usbmux-connect` makes that
an SSH ProxyCommand. Current SSH clients refuse iOS 5's own host keys (RSA
and DSA signed with SHA-1), so the postinst gives sshd an ed25519 one
(OpenSSH 6.7 serves it): the key is made once, and `sshd_config` gains its
`HostKey` line first only when the edited file passes `sshd -t`, the original
kept as `sshd_config.ipad-bootloader`. launchd starts sshd for each
connection, so nothing restarts. Removing the package leaves both in place.

## The autoboot prompt

The display works without SpringBoard: `IOMobileFramebufferGetMainDisplay`
and its layer 0 default surface (1024 x 768, BGRA) take pixels written
straight into them, backlight on. The upright iPad sees that surface turned:
its first pixel is the top right corner, so `screen.c` draws in portrait
(768 x 1024) and maps each pixel. Frames are drawn into memory and copied to
the surface whole, so that the 20 Hz redraws do not flicker. The text is
Adwaita Sans (Inter's design, SIL OFL 1.1), rasterised by
`scripts/make-fonts` into `common/fonts.c` as 4-bit coverage; the shapes are
anti-aliased by 4 x 4 sampling. Nothing divides: the A4 has no divide
instruction.

The Home button comes from IOKit's HID event system
(`IOHIDEventSystemCreate`, `IOHIDEventSystemOpen`): a keyboard event of usage
page 0x0c, usage 0x40, down. Its callback runs from the CFRunLoop, which the
countdown runs in slices of 50 ms.

`ipad-hold` connects through usbmux to port 6150 (`HOLD_PORT`), on which the
daemon listens bound to 127.0.0.1: usbmux connections arrive from there,
Wi-Fi ones cannot. The daemon answers with one line. In bootloader mode it
stays running and keeps answering, so that `ipad-hold` also learns that iOS
is already staying up.

## Serial console

The dock connector's serial pins reach the iAP UART, `/dev/tty.iap`, which
iapd owns; with iapd disabled, `ipad-boot console` opens it (without waiting
for carrier), sets 9600 8N1 with no flow control and modem lines ignored,
canonical input with echo and signals, CR to NL on input and NL to CR NL on
output, flushes it, makes it the controlling terminal (setsid, TIOCSCTTY),
prints a banner and runs `/bin/bash -l` (or `/bin/sh`). bash's line editor
switches the line to raw input itself. The iAP UART driver rejects IXON
(TIOCSETA then fails as a whole with EINVAL), so software flow control stays
off. When the shell exits, launchd starts
the console again; when the UART cannot be opened, it waits 10 s first.

The termios structure and ioctl numbers are Darwin's 32-bit ones, written
by hand (`struct termios` is 44 bytes; TIOCGETA `0x402c7413`, TIOCSETA
`0x802c7414`, TIOCSCTTY `0x20007461`).

## Build constraints

As for the launchers: clang `-target armv7-apple-ios5.0 -marm`, cctools'
ld64, ldid, a link-only libSystem stub, `ios/lib/start.s` as the entry, and
extern declarations written by hand (no SDK). The A4 has no divide
instruction and no division helper is linked: decimal output uses
`snprintf` or subtraction (`decimal()`), and `scripts/build-ios` fails when
an object needs a division helper. Log lines are written whole with
`write()`.

`prebuilt/<device>/SOURCES` is the digest of the sources (`scripts/sources-digest`);
`scripts/test` fails when it is stale, and with the toolchain configured,
rebuilds `ipad-boot` and requires the same bytes and a warning-free build.
