# Linux systems for ipad-bootloader

ipad-bootloader does not contain Linux. It starts whatever Linux system sits in an ext4
file system on the iPad's flash, as long as that file system holds `/boot/payload.bin`.
This page is the contract between the two, then how to build a system and how to flash
it over USB.

## The contract

- **A partition with an ext4 file system.** The helper scans every partition iOS shows in
  its partition table (`/dev/rdisk0s1sN`), and lists those holding an ext2/3/4 superblock.
  The installer makes one, named `Linux` (step 4); `./partition add NAME MIB` adds others.
  Supported: 4 KiB blocks and extents (what `mke2fs -t ext4` gives today). A journal that
  still needs recovery is refused, since the newest files may be in it: Linux must stop
  cleanly, or run `e2fsck` at its next start.
- **`/boot/payload.bin` in it,** at most `PAYLOAD_MAX` bytes (8 MiB on the iPad 1), made by
  `scripts/make-payload`:

  ```
  offset 0        the trampoline, exactly 4096 bytes (prebuilt/<device>/trampoline.bin)
  offset 4096     the zImage (its magic 0x016f2818 at offset 0x24 of the zImage)
                  the device tree blob, appended to the zImage
  (4 KiB aligned) an initramfs, optional
  ```

  When there is an initramfs, the trampoline's last 16 bytes are its header: `"IRD1"`, the
  initramfs's offset in the payload, its length, 0 (little-endian). The trampoline copies it
  to 0x48000000 and the device tree's `/chosen` `linux,initrd-start` and `linux,initrd-end`
  (which must exist, as placeholders, in the dts) are set to match. Without one, the
  kernel uses its built-in initramfs or none.
- **The volume label names the system.** It is what the boot menu shows (`mke2fs -L
  Debian`, or `e2label`); without one, the partition's name is shown.
- **Linux finds its own root.** The payload is the kernel; which partition it mounts as `/`
  is up to the system (its command line, its initramfs).
- **Optional: `/boot/next`,** one line Linux writes before rebooting, read once by the
  bootloader at the next start: `bootloader TOKEN` keeps iOS up (reboot to the bootloader),
  `poweroff TOKEN` powers the iPad off from iOS. TOKEN is new each time (iOS cannot write
  the ext4, so the bootloader remembers the last token instead of deleting the file).

What happens at boot:

| The flash holds | The screen shows |
|---|---|
| no partition with a system to start | **Nothing to boot**, with what each ext partition lacks; iOS stays up |
| one | the **Autoboot** countdown, then that system |
| several | **Choose a system**: tap one to start it; the countdown starts the one started last |

Home, `scripts/ipad-hold` over USB, or `ipad-boot stop` stop the countdown in every case.
`ipad-boot systems` (on the iPad) lists what the helper finds, and `ipad-boot boot N`
starts system N (its partition number) by hand.

## Building a system

Any Linux build works as long as the kernel runs on the device and the result follows the
contract above. The sequence:

1. Build a kernel (`zImage`) and the device tree (`k48ap.dtb` for the iPad 1) for the
   device, and the root file system.
2. Make the payload:

   ```sh
   scripts/make-payload zImage k48ap.dtb payload.bin                 # no initramfs
   scripts/make-payload zImage k48ap.dtb initramfs.cpio.gz payload.bin
   scripts/make-payload --device ipad1_1 ...                         # another device's trampoline
   ```

   It checks the zImage magic, the device tree's placeholders when an initramfs is given,
   and the size limit.
3. Make the ext4 image with the root file system and the payload in it, a whole number of
   4 KiB blocks, no larger than the partition (the installer's step 4 shows its size):

   ```sh
   mkdir -p rootfs/boot && cp payload.bin rootfs/boot/payload.bin
   mke2fs -t ext4 -b 4096 -L MySystem -d rootfs system.ext4 900M
   ```

### Example: Buildroot (buildroot-apple, `ipad1_defconfig`)

buildroot-apple builds the iPad 1's kernel with a RAM root built in, the device tree and
`rootfs.cpio`; its post-image step already writes `output/images/payload.bin` in the format
above (trampoline, zImage, dtb). To make an image for ipad-bootloader from its output:

```sh
cd buildroot-apple && make ipad1_defconfig && make
img=output/images
/path/to/ipad-bootloader/scripts/make-payload $img/zImage $img/k48ap.dtb $img/payload.bin
mkdir -p rootfs && (cd rootfs && cpio -idm < ../$img/rootfs.cpio)
mkdir -p rootfs/boot && cp $img/payload.bin rootfs/boot/payload.bin
mke2fs -t ext4 -b 4096 -L Buildroot -d rootfs buildroot.ext4 512M
```

Run `make-payload` so the payload carries ipad-bootloader's trampoline, which leaves the
screen as iBEC left it (no blue fill) and knows the IRD1 header.

### The NAND drivers

Linux on these iPads reads and writes the flash through drivers that are not in mainline
(on the iPad 1: the H2FMI controller, VSVFL, YAFTL and LwVM). They are part of the Linux
system, its kernel and its userland, not of ipad-bootloader: ipad-bootloader only reads the
ext4 from iOS, through iOS's own driver.

## Flashing it over USB

With the iPad in iOS (hold it there with Home during the countdown, or `scripts/ipad-hold`
before it starts) and connected by its cable:

```sh
./flash system.ext4
```

It checks the image (ext4 magic, block size, fits the partition, which must not be mounted),
writes it over the cable, reads it back and compares the SHA-256, then asks the launcher
whether it finds a payload it can start; it offers to restart into the new system.
`./flash --partition NAME system.ext4` writes another partition (`./partition list` shows
them); System and Data are refused. `./install --image
system.ext4` does the same as part of the installation (step 6), followed by a trial boot.

Over the network instead, from a running Linux, the system can update itself: replacing
`/boot/payload.bin` in its own root changes the kernel the bootloader starts next time.
