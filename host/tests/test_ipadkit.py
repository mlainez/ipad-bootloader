# SPDX-License-Identifier: GPL-2.0-only
"""Host tests of ipadkit's pure parts: the GPT parser on a table made here, and the flash
check against the profile."""
import os
import struct
import sys
import unittest
import uuid
import zlib

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
from ipadkit import flash, gpt  # noqa: E402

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


class Flash(unittest.TestCase):
    def test_check(self):
        have = "\n".join(flash.profile() + ["extra=1"])
        self.assertIsNone(flash.check(have))
        other = have.replace("device-readid=1174693932", "device-readid=1")
        self.assertIn("device-readid is 1 here", flash.check(other))
        self.assertIn("missing", flash.check("\n".join(flash.profile()[1:])))


if __name__ == "__main__":
    unittest.main()
