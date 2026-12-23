# SPDX-License-Identifier: GPL-2.0-only
"""The iPad's fastboot code (common/fastboot.c, ios/launcher/image.c) driven by the standard
fastboot program, over TCP: test_fastboot.py FASTBOOT_TCP (common/test/fastboot_tcp.c)."""
import os
import random
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
from ipadkit import payload  # noqa: E402

SERVER = os.path.abspath(sys.argv.pop(1))
MB = 1 << 20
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


@unittest.skipUnless(shutil.which("fastboot"), "no fastboot program")
class Program(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.file("System", bytes(4096))
        self.disk = random.Random(1).randbytes(80 * MB)
        self.file("Nerves", self.disk)
        self.server = subprocess.Popen([SERVER, self.dir.name], stdout=subprocess.PIPE)
        self.port = int(self.server.stdout.readline())

    def tearDown(self):
        self.assertIsNone(self.server.poll(), "the server crashed")
        self.server.kill()
        self.server.wait()
        self.server.stdout.close()
        self.dir.cleanup()

    def file(self, name, data=None):
        path = os.path.join(self.dir.name, name)
        if data is not None:
            with open(path, "wb") as f:
                f.write(data)
        return path

    def read(self, name):
        with open(self.file(name), "rb") as f:
            return f.read()

    def fastboot(self, *args, ok=True):
        p = subprocess.run(["fastboot", "-s", "tcp:127.0.0.1:%d" % self.port] + list(args), timeout=60,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.assertEqual(p.returncode == 0, ok, p.stdout)
        return p.stdout.decode()

    def test_getvar(self):
        self.assertIn("product: iPad1,1", self.fastboot("getvar", "product"))
        every = self.fastboot("getvar", "all")
        for line in ("partition-size:Nerves:0x5000000", "partition-type:System:hfs", "partition-writable:System:no",
                     "partition-writable:Nerves:yes", "max-download-size:0x2000000"):
            self.assertIn(line, every)
        self.assertIn("no such variable", self.fastboot("getvar", "nothing"))

    def test_boot(self):
        ramdisk = os.urandom(5000)
        self.fastboot("boot", self.file("k", ZIMAGE + DTB), self.file("r", ramdisk))
        self.assertEqual(self.read("booted"), payload.build(ZIMAGE, DTB, ramdisk))
        self.fastboot("boot", "--header-version", "2", "--dtb", self.file("d", DTB), self.file("z", ZIMAGE),
                      self.file("r"))
        self.assertEqual(self.read("booted"), payload.build(ZIMAGE, DTB, ramdisk))
        whole = payload.build(ZIMAGE, DTB)
        self.fastboot("boot", self.file("p", whole))
        self.assertEqual(self.read("booted"), whole)
        os.unlink(self.file("booted"))
        self.assertIn("no device tree", self.fastboot("boot", self.file("z"), ok=False))
        self.assertIn("larger", self.fastboot("boot", self.file("b", ZIMAGE + DTB + bytes(8 * MB)), ok=False))
        self.assertIn("not a payload", self.fastboot("boot", self.file("e", b"\x7fELF" + bytes(9000)), ok=False))
        self.assertFalse(os.path.exists(self.file("booted")))

    def test_fetch(self):
        self.fastboot("fetch", "Nerves", self.file("out"))      # 80 MB in two pieces
        self.assertEqual(self.read("out"), self.disk)
        self.fastboot("fetch", "nerves", self.file("out2"))     # any case
        self.assertEqual(self.read("out2"), self.disk)
        self.fastboot("fetch", "Missing", self.file("none"), ok=False)

    def test_flash(self):
        small = os.urandom(3 * MB + 5000)                       # one download, not whole blocks
        self.fastboot("flash", "Nerves", self.file("small", small))
        padded = small + bytes(-len(small) % 4096)
        self.assertEqual(self.read("Nerves"), padded + self.disk[len(padded):])
        large = os.urandom(40 * MB) + bytes(10 * MB) + b"abcd" * MB + os.urandom(9 * MB)
        self.fastboot("flash", "Nerves", self.file("large", large))     # sparse, in pieces
        self.assertEqual(self.read("Nerves"), large + self.disk[len(large):])
        self.assertIn("Nerves holds 80 MB, the image is 81 MB: nothing was written",
                      self.fastboot("flash", "Nerves", self.file("huge", os.urandom(80 * MB + 4096)), ok=False))
        self.assertEqual(self.read("Nerves"), large + self.disk[len(large):])
        self.fastboot("erase", "NERVES")
        self.assertEqual(self.read("Nerves"), bytes(80 * MB))
        self.assertIn("never written", self.fastboot("flash", "System", self.file("x", b"x" * 4096), ok=False))
        self.fastboot("erase", "System", ok=False)
        self.fastboot("erase", "system", ok=False)
        self.assertEqual(self.read("System"), bytes(4096))
        self.assertNotIn("System", self.read("commands").decode())

    def test_control(self):
        for command in (["reboot"], ["reboot", "bootloader"], ["continue"], ["oem", "systems"], ["oem", "poweroff"],
                        ["oem", "boot", "Nerves"]):
            self.fastboot(*command)
        self.assertEqual(self.read("commands").decode().splitlines(),
                         ["ipad-boot reboot", "ipad-boot reboot bootloader", "ipad-boot boot", "ipad-boot systems",
                          "ipad-boot reboot poweroff", "ipad-boot boot Nerves"])
        self.fastboot("oem", "rm", ok=False)
        self.assertIn("oem poweroff", self.fastboot("oem", "help"))

    def raw(self, *messages):
        """the replies to MESSAGES, as another program might send them"""
        with socket.create_connection(("127.0.0.1", self.port), timeout=10) as s:
            f = s.makefile("rwb")
            f.write(b"FB01")
            for m in messages:
                f.write(struct.pack(">Q", len(m)) + m)
            f.flush()
            self.assertEqual(f.read(4), b"FB01")
            return [f.read(struct.unpack(">Q", f.read(8))[0]) for _ in messages]

    def test_hostile(self):
        ptp = struct.pack("<IHHII", 16, 1, 0x1002, 0, 1)        # what photo software sends
        for reply in self.raw(ptp, b"\0" * 20, b"fetch:Nerves:1:1000", b"fetch:Nerves:5000000:1000",
                              b"fetch:Nerves:fffffffffffff000:2000", b"download:zz", b"download:ffffffff", b"boot",
                              b"flash:Nerves", b"flash:" + b"N" * 400, b"erase:"):
            self.assertEqual(reply[:4], b"FAIL", reply)
        head = struct.pack("<IHHHHIIII", 0xed26ff3a, 1, 0, 28, 12, 4096, 4, 1, 0)
        for bad in (head[:20], head, head + struct.pack("<HHII", 0xcac1, 0, 5, 12 + 5 * 4096) + bytes(5 * 4096),
                    head + struct.pack("<HHII", 0xcac1, 0, 4, 12) + bytes(4 * 4096),
                    head + struct.pack("<HHII", 0x1234, 0, 1, 12)):
            replies = self.raw(b"download:%08x" % len(bad), bad)    # DATA, then OKAY
            self.assertEqual([r[:4] for r in replies], [b"DATA", b"OKAY"])
            self.assertEqual(self.raw(b"flash:Nerves")[0][:4], b"FAIL")
        self.assertEqual(self.read("Nerves"), self.disk)


if __name__ == "__main__":
    unittest.main()
