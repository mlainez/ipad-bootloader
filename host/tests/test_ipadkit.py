# SPDX-License-Identifier: GPL-2.0-only
"""Host tests of ipadkit's pure parts: the GPT parser on a table made here, the flash check
against the profile, and the device descriptions."""
import os
import struct
import sys
import tempfile
import unittest
import unittest.mock
import uuid
import zlib

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
from ipadkit import device, flash, gpt, parts, session, steps, usbmux  # noqa: E402

S = gpt.SECTOR


def make_gpt(parts, last_usable=3888585):
    """sectors 0..5 of a disk with PARTS [(name, first, last)], as LwVM presents it"""
    entries = bytearray(128 * 128)
    for i, (name, first, last) in enumerate(parts):
        e = uuid.UUID("48465300-0000-11aa-aa11-00306543ecac").bytes_le + uuid.uuid4().bytes_le
        e += struct.pack("<QQQ", first, last, 0) + name.encode("utf-16-le").ljust(72, b"\0")
        entries[i * 128:(i + 1) * 128] = e
    h = bytearray(92)
    h[:8] = b"EFI PART"
    struct.pack_into("<IIII", h, 8, 0x10000, 92, 0, 0)
    struct.pack_into("<QQQQ", h, 24, 1, last_usable + 1, 6, last_usable)
    h[56:72] = uuid.uuid4().bytes_le
    struct.pack_into("<QIII", h, 72, 2, 128, 128, zlib.crc32(bytes(entries)))
    struct.pack_into("<I", h, 16, zlib.crc32(bytes(h)))
    disk = bytearray(6 * S)
    disk[S:S + 92] = h
    disk[2 * S:2 * S + len(entries)] = entries
    return bytes(disk)


class Gpt(unittest.TestCase):
    def test_parse(self):
        raw = make_gpt([("System", 6, 271817), ("Data", 271818, 3626441), ("Linux", 3626442, 3888585)])
        t = gpt.parse(raw)
        self.assertEqual([p["name"] for p in t["partitions"]], ["System", "Data", "Linux"])
        self.assertEqual(t["partitions"][2]["first"], 3626442)
        self.assertEqual(t["last_usable"], 3888585)
        self.assertIn("Linux      1024 MiB", "\n".join(gpt.describe(t)))

    def test_damaged(self):
        raw = bytearray(make_gpt([("System", 6, 271817)]))
        raw[2 * S + 40] ^= 1                    # an entry byte: the entries' CRC fails
        with self.assertRaises(gpt.GptError):
            gpt.parse(bytes(raw))
        with self.assertRaises(gpt.GptError):
            gpt.parse(b"\0" * (6 * S))


class Systems(unittest.TestCase):
    def test_startable(self):
        text = ("3  can start  Nerves           Partition 3 (Nerves), its own launcher\n"
                "4  cannot     Debian           Debian (partition 4): no /boot/payload.bin\n"
                "5  can start  My system        Partition 5 (Linux)\nlast started: 3\n")
        self.assertEqual(steps.startable(text), [(3, "Nerves"), (5, "My system")])
        self.assertEqual(steps.startable("no partition holds an ext4 file system\n"), [])


class Flash(unittest.TestCase):
    def test_check(self):
        d = device.load("ipad1_1")
        have = "\n".join(flash.profile(d) + ["extra=1"])
        self.assertIsNone(flash.check(have, d))
        other = have.replace("device-readid=1174693932", "device-readid=1")
        self.assertIn("device-readid is 1 here", flash.check(other, d))
        self.assertIn("missing", flash.check("\n".join(flash.profile(d)[1:]), d))


class Devices(unittest.TestCase):
    def test_supported(self):
        ds = device.supported()
        self.assertTrue(ds)
        for d in ds:
            for f in ("device.h", "flash_profile.h", "build-ios.sh", "disable.list", "ipad-bootloader.conf",
                      "bootchain/derive.py", "bootchain/expected.txt", "debian/preinst"):
                self.assertTrue(os.path.isfile(d.path(f)), (d.key, f))
            h = open(d.path("device.h")).read()
            self.assertIn('#define DEVICE_NAME "%s"' % d.model, h)
            self.assertIn('#define DEVICE_BUILD "%s"' % d.build, h)
            self.assertIn('#define DEVICE_IOS "%s"' % d.ios, h)
            self.assertTrue(d.conf["ipsw_url"].endswith("/" + d.conf["ipsw_name"]))
            self.assertEqual(len(d.conf["ipsw_sha1"]), 40)
            self.assertTrue(d.loader_files and d.apple_files)
        self.assertEqual(device.match("iPad1,1", "9B206").key, "ipad1_1")
        self.assertIsNone(device.match("iPad1,1", "8J2"))
        self.assertIsNone(device.match("iPad2,1", "9B206"))


class Parts(unittest.TestCase):
    STATUS = ("pending=no\npartition=1 System 6 271615 1061\npartition=2 Data 271616 3626441 13104\n"
              "partition=3 Nerves 3626442 3888585 1024\npartition=4 Debian 3888586 4019657 512\n"
              "fs=3 unknown -\nfs=4 ext My Debian\nchunk_mib=16\nfree=4019658 4023999 16\n"
              "data_fs_mib=13104\n")

    def table(self, text):
        out = {}
        for line in text.splitlines():
            k, v = line.split("=", 1)
            out.setdefault(k, []).append(v)
        return parts.Table(out)

    def test_status(self):
        t = self.table(self.STATUS)
        self.assertEqual([p.name for p in t.partitions], ["System", "Data", "Nerves", "Debian"])
        self.assertEqual(t.named("Debian").device, "/dev/rdisk0s1s4")
        self.assertEqual(t.named("Debian").label, "My Debian")
        self.assertEqual(t.named("Debian").contents, "ext4 'My Debian'")
        self.assertEqual(t.number(3).contents, "neither ext4 nor HFS")
        self.assertEqual(t.free, [(4019658, 4023999, 16)])
        self.assertFalse(t.pending)
        self.assertIsNone(t.named("Linux"))
        self.assertEqual(len(t.describe()), 1 + 4 + 1 + 1)

    def test_pending(self):
        self.assertTrue(self.table(self.STATUS.replace("pending=no", "pending=yes")).pending)



class Unlisted(unittest.TestCase):
    """an iPad usbmuxd serves but does not list"""

    def found(self, listed, on_usb, answering):
        with unittest.mock.patch.object(usbmux, "_apple_on_usb", lambda: on_usb), \
             unittest.mock.patch.object(usbmux, "_answers", lambda n: n in answering):
            return usbmux._unlisted(listed)

    def test_one_hidden(self):
        self.assertEqual(self.found([], {"a": 4762}, {3}), [{"id": 3, "udid": "a", "product_id": 4762}])
        listed = [{"id": 1, "udid": "b", "product_id": 4762}]
        self.assertEqual(self.found(listed, {"a": 4762, "b": 4762}, {1, 2}),
                         [{"id": 2, "udid": "a", "product_id": 4762}])

    def test_never_guesses(self):
        self.assertEqual(self.found([], {"a": 4762, "b": 4762}, {1, 2}), [])
        self.assertEqual(self.found([], {"a": 4762}, {1, 2}), [])
        self.assertEqual(self.found([], {"a": 4762}, set()), [])
        self.assertEqual(self.found([], {}, {1}), [])

    def test_sysfs(self):
        with tempfile.TemporaryDirectory() as top:
            for name, vendor, product, serial in (("1-1", "05ac", "129a", "a"), ("1-2", "05ac", "024f", "k"),
                                                  ("1-3", "0525", "a4aa", "g"), ("1-4", "05ac", "129a", None)):
                os.mkdir(os.path.join(top, name))
                for key, value in (("idVendor", vendor), ("idProduct", product), ("serial", serial)):
                    if value is not None:
                        with open(os.path.join(top, name, key), "w") as f:
                            f.write(value + "\n")
            with unittest.mock.patch.object(usbmux, "SYSFS", top):
                self.assertEqual(usbmux._apple_on_usb(), {"a": 0x129A})


class Stream(unittest.TestCase):
    """a file sent to a command, with a local shell in the place of ssh"""

    def stream(self, command, size):
        s = session.Session("0" * 40, os.devnull)
        s._ssh = lambda: ["sh", "-c"]
        seen = []
        with tempfile.NamedTemporaryFile() as f:
            f.write(b"x" * size)
            f.flush()
            r = s.stream(command, f.name, lambda sent, total: seen.append((sent, total)))
        os.rmdir(s._dir)
        return r, seen

    def test_all_of_it_arrives(self):
        r, seen = self.stream("wc -c", 3 << 20)
        self.assertEqual((r.returncode, int(r.stdout)), (0, 3 << 20))
        self.assertEqual(seen[-1], (3 << 20, 3 << 20))

    def test_command_that_stops_reading(self):
        r, _ = self.stream("echo full; exit 1", 3 << 20)
        self.assertEqual((r.returncode, r.stdout), (1, b"full\n"))


if __name__ == "__main__":
    unittest.main()
