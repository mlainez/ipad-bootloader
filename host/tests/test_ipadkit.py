# SPDX-License-Identifier: GPL-2.0-only
"""Host tests of ipadkit's pure parts: the GPT parser on a table made here, the flash check
against the profile, and the device descriptions."""
import ast
import glob
import os
import re
import shutil
import struct
import subprocess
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

    def test_a_listed_one_needs_no_search(self):
        listed = {"DeviceList": [{"DeviceID": 4, "Properties": {
            "ConnectionType": "USB", "SerialNumber": "a", "ProductID": 4762}}]}
        with unittest.mock.patch.object(usbmux, "_open"), \
             unittest.mock.patch.object(usbmux, "_message", lambda s, d: listed), \
             unittest.mock.patch.object(usbmux, "_unlisted", return_value=[{"id": 5, "udid": "b"}]) as search:
            self.assertEqual([d["id"] for d in usbmux.devices("a")], [4])
            search.assert_not_called()
            self.assertEqual([d["id"] for d in usbmux.devices("b")], [5])
            self.assertEqual([d["id"] for d in usbmux.devices()], [4, 5])

    def test_one_that_does_not_answer(self):
        with unittest.mock.patch.object(usbmux, "_open"), \
             unittest.mock.patch.object(usbmux, "_message", side_effect=TimeoutError):
            self.assertFalse(usbmux._answers(1))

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


class HostKey(unittest.TestCase):
    """The commands that give sshd an ed25519 host key, run in a folder here with a stand-in sshd."""
    CONFIG = "Port 22\nHostKey /etc/ssh/ssh_host_rsa_key\n"

    def run_in(self, d, sshd_status):
        sshd = os.path.join(d, "sshd")
        with open(sshd, "w") as f:
            f.write("#!/bin/sh\nexit %d\n" % sshd_status)
        os.chmod(sshd, 0o755)
        script = steps.ADD_HOST_KEY.replace("cd /etc/ssh\n", "cd %s\n" % d).replace("/usr/sbin/sshd", sshd)
        return subprocess.run(["sh", "-c", script], capture_output=True).returncode

    def read(self, d, name):
        with open(os.path.join(d, name)) as f:
            return f.read()

    @unittest.skipUnless(shutil.which("ssh-keygen"), "needs ssh-keygen")
    def test_add(self):
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, "sshd_config"), "w") as f:
                f.write(self.CONFIG)
            # refused by sshd: the config in use stays; the next run still adds the key
            self.assertNotEqual(self.run_in(d, 1), 0)
            self.assertEqual(self.read(d, "sshd_config"), self.CONFIG)
            self.assertEqual(self.run_in(d, 0), 0)
            self.assertEqual(self.read(d, "sshd_config"),
                             "HostKey /etc/ssh/ssh_host_ed25519_key\n" + self.CONFIG)
            self.assertEqual(self.read(d, "sshd_config.ipad-bootloader"), self.CONFIG)
            self.assertTrue(self.read(d, "ssh_host_ed25519_key.pub").startswith("ssh-ed25519 "))


class Trust(unittest.TestCase):
    def test_line(self):
        with tempfile.TemporaryDirectory() as d:
            hosts = os.path.join(d, "known_hosts")
            session.Session("abc", hosts).trust("ssh-ed25519 AAAA root@somewhere\n")
            with open(hosts) as f:
                self.assertEqual(f.read(), "ipad-abc ssh-ed25519 AAAA\n")


class Formats(unittest.TestCase):
    def test_every_format_gets_its_values(self):
        """"..." % (a, b) and "..." % ((a,) * n) in the host tools: as many values as places"""
        def size(node):
            if isinstance(node, ast.Tuple):
                return len(node.elts)
            if isinstance(node, ast.BinOp) and isinstance(node.op, ast.Mult) and isinstance(node.right, ast.Constant):
                left = size(node.left)
                return left and left * node.right.value
            if isinstance(node, ast.BinOp) and isinstance(node.op, ast.Add):
                left, right = size(node.left), size(node.right)
                return left and right and left + right
            return None
        root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
        checked = 0
        for path in glob.glob(os.path.join(root, "host/ipadkit/*.py")) + [os.path.join(root, n) for n in
                                                                          ("install", "partition", "flash")]:
            with open(path) as f:
                tree = ast.parse(f.read())
            for node in ast.walk(tree):
                if (isinstance(node, ast.BinOp) and isinstance(node.op, ast.Mod) and
                        isinstance(node.left, ast.Constant) and isinstance(node.left.value, str)):
                    values = size(node.right)
                    if values is not None:
                        places = len(re.findall(r"%[-+0 #]*\d*(?:\.\d+)?[a-zA-Z]", node.left.value.replace("%%", "")))
                        self.assertEqual(places, values, "%s:%d" % (path, node.lineno))
                        checked += 1
        self.assertGreater(checked, 20)


if __name__ == "__main__":
    unittest.main()
