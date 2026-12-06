# Devices

One directory per supported iPad and iOS build. Everything that differs between iPads
lives here; `common/` (ipad-boot, its screens and decisions) and `ios/` (the partition
tool, the launcher helper, the ext4 reader, ipad-ioreg) are shared and take what they need
from the device's `device.h`.

| Directory | Device | iOS | Loader | State |
|---|---|---|---|---|
| [ipad1_1](ipad1_1) | iPad 1, `iPad1,1` (K48AP, A4) | 5.1.1 (9B206), Absinthe | `k48ap-hold` (sleep, wake into iBSS/iBEC) | supported |
| [ipad2_1](ipad2_1) | iPad 2 Wi-Fi, `iPad2,1` (K93AP, A5) | 9.3.5 (13G36), iOCaste | kloader + patched iBEC | to port |

Only directories with a `device.conf` are supported; the installer picks one by the iPad's
`hw.machine` and `kern.osversion`, and refuses any other.

## What a device directory holds

| File | Used by | What |
|---|---|---|
| `device.conf` | host tools, `scripts/build-ios` | identity (`model`, `build`, `ios`, `name`), package name, Apple's restore image (`ipsw_*`), the loader files the package installs (`loader_files`), the derived Apple files (`apple_files`), other launchers to warn about |
| `device.h` | the iOS programs | the same identity (`DEVICE_NAME`, `DEVICE_BUILD`, `DEVICE_IOS`), the console TTY, `HOLD_PORT`, the helpers to try, and the loader's command line (`LOADER_ARGS`) with the largest payload it stages (`PAYLOAD_MAX`) |
| `flash_profile.h` | helper, ipad-partition, installer | the flash geometry that is supported; anything else stops before a write |
| `build-ios.sh` | `scripts/build-ios` (sourced) | builds the loader and the bare-metal boot code into `$out`, adds their names to `built`, writes `$b/assets.h` (what the helper verifies) |
| `bootchain/derive.py IPSW PREBUILT OUT` | installer step 3 | Apple's loaders from the restore image, patched, under OUT at their install paths, checked against `bootchain/expected.txt` |
| `trampoline.S` | `build-ios.sh`, `scripts/make-payload` | the first 4 KiB of every payload (docs/IMAGES.md) |
| `disable.list` | ipad-boot enable/disable | launchd jobs bootloader mode turns off (never the untether, sshd, lockdownd...) |
| `ipad-bootloader.conf`, `*.plist`, `debian/` | the package | configuration, LaunchDaemons, maintainer scripts (preinst refuses any other device) |

`prebuilt/<directory>/` holds the device's built programs; `scripts/build-ios <directory>`
rebuilds them and `scripts/test` checks they match their sources.

## Adding a device

1. Copy `ipad1_1` to a new directory named after the model (`ipad2_1` for `iPad2,1`).
2. Fill in `device.conf` and `device.h`: identity, restore image, console, loader.
3. Write the loader path: whatever starts a payload from the running iOS on that device
   (`k48ap-hold` on the A4; kloader with a patched iBEC on the A5), its `build-ios.sh`,
   `bootchain/derive.py` and `expected.txt`, and its `trampoline.S` (RAM base, watchdog,
   display handover).
4. Measure the flash and write `flash_profile.h` from what `ipad-ioreg IOFlashStorageDevice`
   reports; establish `disable.list` on the device with runtime `launchctl unload` first.
5. `scripts/build-ios <directory>`, `scripts/test`, then the installer on a device whose
   data is backed up.
