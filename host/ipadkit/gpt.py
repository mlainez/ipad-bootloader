# SPDX-License-Identifier: GPL-2.0-only
"""The GPT iOS 5's LwVM presents on /dev/rdisk0s1, in 4096-byte sectors: the header at
sector 1, its entries from the sector the header names (128 bytes each)."""
import struct
import uuid
import zlib

SECTOR = 4096


class GptError(Exception):
    pass


def parse(raw):
    """The partitions of the table whose first sectors are RAW (sector 0 onwards, enough to
    hold the header and the entries): [{'n', 'name', 'first', 'last', 'type'}], with
    'disk_last' (the last usable sector) and 'sectors_used' in a dict."""
    if len(raw) < 2 * SECTOR:
        raise GptError("too short")
    h = raw[SECTOR:SECTOR + 92]
    if h[:8] != b"EFI PART":
        raise GptError("no GPT header at sector 1")
    size, = struct.unpack_from("<I", h, 12)
    crc, = struct.unpack_from("<I", h, 16)
    hb = bytearray(raw[SECTOR:SECTOR + size])
    hb[16:20] = b"\0\0\0\0"
    if zlib.crc32(bytes(hb)) & 0xffffffff != crc:
        raise GptError("the GPT header's checksum is wrong")
    first_usable, last_usable = struct.unpack_from("<QQ", h, 40)
    entries_lba, count, entry_size, entries_crc = struct.unpack_from("<QIII", h, 72)
    start, length = entries_lba * SECTOR, count * entry_size
    if len(raw) < start + length:
        raise GptError("the entries are past what was read")
    table = raw[start:start + length]
    if zlib.crc32(table) & 0xffffffff != entries_crc:
        raise GptError("the GPT entries' checksum is wrong")
    parts = []
    for i in range(count):
        e = table[i * entry_size:(i + 1) * entry_size]
        if e[:16] == b"\0" * 16:
            continue
        first, last = struct.unpack_from("<QQ", e, 32)
        name = e[56:128].decode("utf-16-le", errors="replace").split("\0")[0]
        parts.append({"n": i + 1, "name": name, "first": first, "last": last,
                      "type": str(uuid.UUID(bytes_le=bytes(e[:16])))})
    return {"partitions": parts, "first_usable": first_usable, "last_usable": last_usable}


def describe(table):
    """Lines describing TABLE, sizes in MiB."""
    lines = []
    for p in table["partitions"]:
        mib = (p["last"] - p["first"] + 1) * SECTOR >> 20
        lines.append("%-8s %6d MiB  (sectors %d-%d)" % (p["name"], mib, p["first"], p["last"]))
    return lines
