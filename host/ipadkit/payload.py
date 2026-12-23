# SPDX-License-Identifier: GPL-2.0-only
"""The payload Linux starts from (docs/IMAGES.md): the device's trampoline, the zImage with its
device tree appended, and an optional initramfs."""
import os
import struct

from . import REPO

TRAMPOLINE_SIZE = 4096
IRD1_OFF = TRAMPOLINE_SIZE - 16
INITRD_PHYS = 0x48000000
PAYLOAD_MAX = 8 << 20
ZIMAGE_MAGIC = 0x016F2818
FDT_MAGIC = 0xD00DFEED
FDT_BEGIN_NODE, FDT_END_NODE, FDT_PROP, FDT_NOP, FDT_END = 1, 2, 3, 4, 9


class PayloadError(Exception):
    pass


def fail(message):
    raise PayloadError(message)


def set_initrd(dtb, start, end):
    magic, _, off_struct, off_strings = struct.unpack_from(">IIII", dtb, 0)
    if magic != FDT_MAGIC:
        fail("DTB is not a device tree blob")
    p, path, found = off_struct, [], {}
    while True:
        (token,) = struct.unpack_from(">I", dtb, p)
        p += 4
        if token == FDT_BEGIN_NODE:
            e = dtb.index(b"\0", p)
            path.append(dtb[p:e].decode())
            p = (e + 4) & ~3
        elif token == FDT_END_NODE:
            path.pop()
        elif token == FDT_PROP:
            length, nameoff = struct.unpack_from(">II", dtb, p)
            p += 8
            e = dtb.index(b"\0", off_strings + nameoff)
            name = dtb[off_strings + nameoff:e].decode()
            if path == ["", "chosen"] and name in ("linux,initrd-start", "linux,initrd-end"):
                if length != 4:
                    fail(name + " is not one cell")
                found[name] = p
            p = (p + length + 3) & ~3
        elif token == FDT_END:
            break
        elif token != FDT_NOP:
            fail("unexpected device tree token")
    if len(found) != 2:
        fail("an initramfs needs the device tree's /chosen linux,initrd-start and -end (placeholders)")
    struct.pack_into(">I", dtb, found["linux,initrd-start"], start)
    struct.pack_into(">I", dtb, found["linux,initrd-end"], end)


def is_zimage(data, at=0):
    return len(data) >= at + 0x30 and struct.unpack_from("<I", data, at + 0x24)[0] == ZIMAGE_MAGIC


def is_payload(data):
    """True for a finished payload: a trampoline, then a zImage."""
    return is_zimage(data, TRAMPOLINE_SIZE)


def split_dtb(kernel):
    """A zImage and the device tree appended to it (b"" when there is none)."""
    start, end = struct.unpack_from("<II", kernel, 0x28)
    size = end - start
    if 0x30 <= size <= len(kernel) - 8 and struct.unpack_from(">I", kernel, size)[0] == FDT_MAGIC:
        return kernel[:size], kernel[size:]
    return kernel, b""


def build(kernel, dtb, initrd=b"", device="ipad1_1"):
    """The payload's bytes."""
    path = os.path.join(REPO, "prebuilt", device, "trampoline.bin")
    if not os.path.isfile(path):
        fail("no %s: no trampoline for the device %s" % (path, device))
    with open(path, "rb") as f:
        trampoline = bytearray(f.read())
    if len(trampoline) != TRAMPOLINE_SIZE or trampoline[IRD1_OFF:] != b"IRD1" + bytes(12):
        fail("%s is not the 4 KiB trampoline with an empty IRD1 header" % path)
    if not is_zimage(kernel):
        fail("ZIMAGE is not an ARM zImage")
    dtb = bytearray(dtb)
    if initrd:
        set_initrd(dtb, INITRD_PHYS, INITRD_PHYS + len(initrd))
    out = trampoline + kernel + dtb
    if initrd:
        out += bytes(-len(out) % 4096)
        struct.pack_into("<4sIII", out, IRD1_OFF, b"IRD1", len(out), len(initrd), 0)
        out += initrd
    if len(out) > PAYLOAD_MAX:
        fail("the payload is %d bytes, more than the 8 MiB the launcher stages" % len(out))
    return bytes(out)
