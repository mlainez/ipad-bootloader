# SPDX-License-Identifier: GPL-2.0-only
"""The fastboot server against a stand-in for the iPad: what "boot" accepts, and, when the
fastboot program is installed, the commands as it sends them."""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
from ipadkit import fastboot, payload  # noqa: E402

ZIMAGE = bytearray(8192)
struct.pack_into("<III", ZIMAGE, 0x24, payload.ZIMAGE_MAGIC, 0, 8192)
ZIMAGE = bytes(ZIMAGE)
NAMES = b"linux,initrd-start\0linux,initrd-end\0"


def fdt():
    """a device tree with /chosen's two initrd placeholders"""
    u = lambda *n: struct.pack(">%dI" % len(n), *n)
    body = u(1, 0) + u(1) + b"chosen\0\0" + u(3, 4, 0, 0) + u(3, 4, 19, 0) + u(2, 2, 9)
    return u(payload.FDT_MAGIC, 40 + len(body) + len(NAMES), 40, 40 + len(body), 40, 17, 16, 0, len(NAMES),
             len(body)) + body + NAMES


DTB = fdt()
DISK = bytes(range(256)) * 16 * 40              # 40 blocks


class Fake:
    def __init__(self):
        self.commands, self.booted = [], None

    def run(self, command):
        self.commands.append(command)
        if command == "ipad-boot partitions":
            return "partition\t1\tSystem\t%d\npartition\t3\tNerves\t%d" % (4096, len(DISK))
        return "done"

    def boot_ram(self, data):
        self.booted = data
        return "starting"

    def dump(self, name, offset, size):
        return DISK[offset:offset + size]


class Images(unittest.TestCase):
    def test_payload(self):
        whole = payload.build(ZIMAGE, DTB)
        self.assertEqual(fastboot.payload_of(whole), whole)
        self.assertEqual(fastboot.payload_of(ZIMAGE + DTB), whole)

    def test_refused(self):
        for bad in (b"", b"\x7fELF" + bytes(9000), ZIMAGE, b"ANDROID!" + bytes(100)):
            with self.assertRaises(fastboot.Failure):
                fastboot.payload_of(bad)
        with self.assertRaises(fastboot.Failure):
            fastboot.payload_of(payload.build(ZIMAGE, DTB) + bytes(8 << 20))


@unittest.skipUnless(shutil.which("fastboot"), "no fastboot program")
class Program(unittest.TestCase):
    def setUp(self):
        self.ipad = Fake()
        self.server = fastboot.Server(self.ipad, serial="S1")
        self.port = self.server.listen()
        threading.Thread(target=self.server.serve, daemon=True).start()
        self.dir = tempfile.TemporaryDirectory()

    def tearDown(self):
        self.server.sock.close()
        self.dir.cleanup()

    def file(self, name, data=None):
        path = os.path.join(self.dir.name, name)
        if data is not None:
            with open(path, "wb") as f:
                f.write(data)
        return path

    def fastboot(self, *args, ok=True):
        p = subprocess.run(["fastboot", "-s", "tcp:127.0.0.1:%d" % self.port] + list(args), timeout=20,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.assertEqual(p.returncode == 0, ok, p.stdout)
        return p.stdout.decode()

    def test_getvar(self):
        self.assertIn("product: iPad1,1", self.fastboot("getvar", "product"))
        self.assertIn("partition-size:Nerves:0x28000", self.fastboot("getvar", "all"))

    def test_boot(self):
        ramdisk = os.urandom(5000)
        self.fastboot("boot", self.file("k", ZIMAGE + DTB), self.file("r", ramdisk))
        self.assertEqual(self.ipad.booted, payload.build(ZIMAGE, DTB, ramdisk))
        self.fastboot("boot", "--header-version", "2", "--dtb", self.file("d", DTB), self.file("z", ZIMAGE),
                      self.file("r"))
        self.assertEqual(self.ipad.booted, payload.build(ZIMAGE, DTB, ramdisk))
        whole = payload.build(ZIMAGE, DTB)
        self.fastboot("boot", self.file("p", whole))
        self.assertEqual(self.ipad.booted, whole)
        self.ipad.booted = None
        self.assertIn("no device tree", self.fastboot("boot", self.file("z"), ok=False))
        self.assertIsNone(self.ipad.booted)

    def test_fetch(self):
        saved, fastboot.FETCH_MAX = fastboot.FETCH_MAX, 0x10000     # several pieces
        self.server.fixed["max-fetch-size"] = "0x10000"
        try:
            self.fastboot("fetch", "Nerves", self.file("out"))
        finally:
            fastboot.FETCH_MAX = saved
        with open(self.file("out"), "rb") as f:
            self.assertEqual(f.read(), DISK)
        self.fastboot("fetch", "Missing", self.file("none"), ok=False)

    def test_control(self):
        self.fastboot("reboot")
        self.fastboot("reboot", "bootloader")
        self.fastboot("continue")
        self.fastboot("oem", "systems")
        self.assertEqual(self.ipad.commands,
                         ["ipad-boot reboot", "ipad-boot reboot bootloader", "ipad-boot boot", "ipad-boot systems"])
        self.fastboot("oem", "rm", ok=False)
        self.fastboot("flash", "System", self.file("x", b"x" * 4096), ok=False)
        self.fastboot("erase", "Nerves", ok=False)
        self.assertEqual([c for c in self.ipad.commands[4:] if c != "ipad-boot partitions"], [])


if __name__ == "__main__":
    unittest.main()
