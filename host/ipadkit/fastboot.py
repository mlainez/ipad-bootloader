# SPDX-License-Identifier: GPL-2.0-only
"""The fastboot protocol over TCP, each command carried out by an ipad-boot command.

The standard fastboot program talks to this server (fastboot -s tcp:127.0.0.1:PORT); the server
runs ipad-boot on the iPad over the USB cable. The iPad itself has no fastboot service. In the
protocol both ends first send "FB01"; every message after that is an 8-byte big-endian length,
then the data. No command here writes a partition.
"""
import hashlib
import shlex
import socket
import struct

from . import payload

DOWNLOAD_MAX = 64 << 20
FETCH_MAX = 64 << 20
REMOTE_PAYLOAD = "/var/run/ipad-boot-ram.bin"
OEM = {"systems": "ipad-boot systems", "partitions": "ipad-boot partitions", "status": "ipad-boot status",
       "poweroff": "ipad-boot reboot poweroff", "help": None}


class Failure(Exception):
    """A command that fails; its text goes to fastboot."""


class Ipad:
    """ipad-boot on the iPad, over a session.Session."""

    def __init__(self, session):
        self.s = session

    def run(self, command):
        """COMMAND's output; Failure when it fails."""
        p = self.s.run(command, check=False)
        text = (p.stdout + p.stderr).decode(errors="replace").strip()
        if p.returncode:
            raise Failure(text.splitlines()[-1] if text else "%s: exit status %d" % (command, p.returncode))
        return text

    def boot_ram(self, data):
        path = REMOTE_PAYLOAD
        self.s.run("cat > %s" % path, data=data)
        got = self.run("openssl dgst -sha256 %s" % path).split()[-1]
        if got != hashlib.sha256(data).hexdigest():
            raise Failure("the payload arrived damaged on the iPad; nothing was started")
        return self.run("ipad-boot ram %s" % path)

    def dump(self, name, offset, size):
        p = self.s.run("ipad-boot dump %s %d %d" % (shlex.quote(name), offset, size), check=False)
        if p.returncode or len(p.stdout) != size:
            raise Failure(p.stderr.decode(errors="replace").strip() or "the partition did not read completely")
        return p.stdout


def _pages(size, page):
    return (size + page - 1) // page * page


def payload_of(image, device="ipad1_1"):
    """The payload for what "fastboot boot" sent: a finished payload.bin, a zImage with its
    device tree appended, or either in an Android boot image, whose RAM disk is the initramfs."""
    kernel, ramdisk, dtb = image, b"", b""
    if image[:8] == b"ANDROID!":
        if len(image) < 1660:
            raise Failure("the boot image is truncated")
        ksize, _, rsize, _, ssize, _, _, page, version = struct.unpack_from("<9I", image, 8)
        if version > 2:
            raise Failure("boot image header version %d; use 0, 1 or 2" % version)
        if page < 2048 or page > 65536 or page & (page - 1):
            raise Failure("the boot image's page size is not valid")
        if image[64:576].strip(b"\0") or image[608:1632].strip(b"\0"):
            raise Failure("a kernel command line is not supported: put it in the device tree's bootargs")
        dtbo = struct.unpack_from("<I", image, 1632)[0] if version >= 1 else 0
        dsize = struct.unpack_from("<I", image, 1648)[0] if version == 2 else 0
        at, parts = page, []
        for size in (ksize, rsize, ssize, dtbo, dsize):
            parts.append(image[at:at + size])
            if len(parts[-1]) != size:
                raise Failure("the boot image is truncated")
            at += _pages(size, page)
        kernel, ramdisk, dtb = parts[0], parts[1], parts[4]
    if payload.is_payload(kernel):
        if ramdisk or dtb:
            raise Failure("payload.bin is complete: no RAM disk or device tree can be added to it")
        if len(kernel) > payload.PAYLOAD_MAX:
            raise Failure("the payload is %d bytes, more than 8 MiB" % len(kernel))
        return kernel
    if not payload.is_zimage(kernel):
        raise Failure("not a kernel: a zImage or a payload.bin is needed")
    kernel, appended = payload.split_dtb(kernel)
    dtb = dtb or appended
    if not dtb:
        raise Failure("no device tree: append it to the zImage, or use --header-version 2 --dtb FILE")
    try:
        return payload.build(kernel, dtb, ramdisk, device)
    except payload.PayloadError as e:
        raise Failure(str(e))


class Server:
    def __init__(self, ipad, device="ipad1_1", product="iPad1,1", serial="", version=""):
        self.ipad, self.device = ipad, device
        self.fixed = {"version": "0.4", "version-bootloader": version, "product": product, "serialno": serial,
                      "secure": "no", "unlocked": "yes", "is-userspace": "no", "slot-count": "0", "current-slot": "",
                      "max-download-size": "0x%x" % DOWNLOAD_MAX, "max-fetch-size": "0x%x" % FETCH_MAX}
        self.data = b""
        self._sizes = None
        self.sock = socket.socket()
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)

    def listen(self, port=0):
        """Listens on this computer only; the port."""
        self.sock.bind(("127.0.0.1", port))
        self.sock.listen(1)
        return self.sock.getsockname()[1]

    def serve(self):
        while True:
            try:
                c, _ = self.sock.accept()
            except OSError:
                return                          # closed
            with c:
                try:
                    self._client(c)
                except (OSError, EOFError):
                    pass

    # -- the wire

    @staticmethod
    def _read(c, n):
        out = bytearray()
        while len(out) < n:
            chunk = c.recv(min(n - len(out), 1 << 20))
            if not chunk:
                raise EOFError
            out += chunk
        return bytes(out)

    def _message(self, c, limit):
        n = struct.unpack(">Q", self._read(c, 8))[0]
        if n > limit:
            raise EOFError
        return self._read(c, n)

    @staticmethod
    def _send(c, data):
        c.sendall(struct.pack(">Q", len(data)) + data)

    def _client(self, c):
        c.sendall(b"FB01")
        if self._read(c, 4)[:2] != b"FB":
            return
        while True:
            command = self._message(c, 4096).decode(errors="replace")
            try:
                text = self._command(c, command)
            except Failure as e:
                self._send(c, b"FAIL" + str(e).encode()[:250])
            except (OSError, EOFError):
                raise
            except Exception as e:              # the session: no iPad, a timeout
                self._send(c, b"FAIL" + str(e).encode()[:250])
            else:
                self._send(c, b"OKAY" + text.encode()[:250])

    def _info(self, c, text):
        for line in text.splitlines():
            self._send(c, b"INFO" + line.encode()[:250])

    # -- the commands

    def sizes(self):
        """{partition name: bytes}"""
        if self._sizes is None:
            self._sizes = {}
            for line in self.ipad.run("ipad-boot partitions").splitlines():
                f = line.split("\t")
                if len(f) == 4 and f[0] == "partition":
                    self._sizes[f[2]] = int(f[3])
        return self._sizes

    def _size(self, name):
        if name not in self.sizes():
            raise Failure("no partition %s; there are: %s" % (name, ", ".join(self.sizes())))
        return self.sizes()[name]

    def _getvar(self, c, name):
        if name == "all":
            for k, v in self.fixed.items():
                self._info(c, "%s:%s" % (k, v))
            for k, v in self.sizes().items():
                self._info(c, "partition-size:%s:0x%x" % (k, v))
            return ""
        key, _, of = name.partition(":")
        if key == "partition-size" and of:
            return "0x%x" % self._size(of)
        if key in ("has-slot", "is-logical") and of:
            return "no"
        if name in self.fixed:
            return self.fixed[name]
        raise Failure("no variable %s" % name)

    def _command(self, c, command):
        verb, _, rest = command.partition(":")
        if verb == "getvar":
            return self._getvar(c, rest)
        if verb == "download":
            size = int(rest, 16)
            if size > DOWNLOAD_MAX:
                raise Failure("larger than max-download-size")
            self._send(c, b"DATA%08x" % size)
            data = bytearray()
            while len(data) < size:
                data += self._message(c, size - len(data))
            self.data = bytes(data)
            return ""
        if command == "boot":
            if not self.data:
                raise Failure("nothing was downloaded")
            data, self.data = self.data, b""
            self._info(c, self.ipad.boot_ram(payload_of(data, self.device)))
            return ""
        if verb == "fetch":
            return self._fetch(c, rest)
        if command in ("reboot", "reboot-bootloader"):
            self.ipad.run("ipad-boot reboot" + (" bootloader" if command != "reboot" else ""))
            return ""
        if command == "continue":
            self._info(c, self.ipad.run("ipad-boot boot"))
            return ""
        if command.startswith("oem "):
            name = command[4:].strip()
            if name not in OEM:
                raise Failure("no such oem command; there are: " + ", ".join(sorted(OEM)))
            self._info(c, self.ipad.run(OEM[name]) if OEM[name] else "oem " + ", ".join(sorted(OEM)))
            return ""
        if verb in ("flash", "erase"):
            raise Failure("not over fastboot: ./flash --partition NAME IMAGE writes a system")
        raise Failure("unknown command")

    def _fetch(self, c, rest):
        name, *numbers = rest.split(":")
        size = self._size(name)
        try:
            offset, length = (int(n, 16) for n in numbers) if numbers else (0, size)
        except ValueError:
            raise Failure("fetch:NAME:OFFSET:SIZE")
        if offset % 4096 or length % 4096 or length <= 0 or length > FETCH_MAX or offset + length > size:
            raise Failure("the range must be whole 4096-byte blocks in the partition, at most max-fetch-size")
        data = self.ipad.dump(name, offset, length)
        self._send(c, b"DATA%08x" % length)
        self._send(c, data)
        return ""
