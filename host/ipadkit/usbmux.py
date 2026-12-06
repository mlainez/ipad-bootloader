# SPDX-License-Identifier: GPL-2.0-only
"""The iPad's TCP-over-USB, through usbmuxd (built into macOS; on Linux, the usbmuxd package).

usbmuxd's protocol: 16-byte little-endian header (length, version 1, type 8 = plist, tag),
then an XML plist. "ListDevices" lists what is attached; "Connect" turns the socket into a
TCP connection to a port of a device (the port in network byte order). iOS needs no pairing
for this.
"""
import os
import plistlib
import socket
import struct

SOCKET = os.environ.get("USBMUXD_SOCKET_ADDRESS", "/var/run/usbmuxd")
# Inside a toolbox or distrobox container, the host's usbmuxd is under /run/host.
SOCKETS = [SOCKET] if "USBMUXD_SOCKET_ADDRESS" in os.environ else [SOCKET, "/run/host/run/usbmuxd"]
_BASE = {"ClientVersionString": "ipad-bootloader", "ProgName": "ipad-bootloader"}


# On Linux, udev starts usbmuxd only while an iPad in iOS is plugged in.
NOT_RUNNING = ("no iPad in iOS on USB: usbmuxd is not running. On Linux it starts by itself when an iPad "
               "running iOS is plugged in (install the usbmuxd package if it never does); an iPad running "
               "Linux is not reachable this way: restart it into iOS, with scripts/ipad-hold waiting")


class MuxError(Exception):
    pass


def _open():
    for path in SOCKETS:
        s = socket.socket(socket.AF_UNIX)
        try:
            s.connect(path)
            return s
        except OSError:
            s.close()
    raise MuxError(NOT_RUNNING)


def _message(s, d):
    body = plistlib.dumps(dict(_BASE, **d))
    s.sendall(struct.pack("<IIII", 16 + len(body), 1, 8, 1) + body)
    head = b""
    while len(head) < 16:
        chunk = s.recv(16 - len(head))
        if not chunk:
            raise MuxError("usbmuxd closed the connection")
        head += chunk
    n = struct.unpack("<IIII", head)[0]
    data = b""
    while len(data) < n - 16:
        chunk = s.recv(n - 16 - len(data))
        if not chunk:
            raise MuxError("usbmuxd closed the connection")
        data += chunk
    return plistlib.loads(data)


def available():
    """True when usbmuxd answers."""
    try:
        _open().close()
        return True
    except MuxError:
        return False


def devices():
    """The devices attached over USB: [{'id': n, 'udid': ..., 'product_id': ...}]."""
    s = _open()
    try:
        found = _message(s, {"MessageType": "ListDevices"}).get("DeviceList", [])
    finally:
        s.close()
    out = []
    for d in found:
        p = d.get("Properties", {})
        if p.get("ConnectionType") == "USB":
            out.append({"id": d["DeviceID"], "udid": p.get("SerialNumber", ""), "product_id": p.get("ProductID")})
    return out


def connect(port, udid=None):
    """A socket connected to TCP PORT of the device UDID (or the only one attached)."""
    found = devices()
    if udid:
        found = [d for d in found if d["udid"] == udid]
    if not found:
        raise MuxError("no iPad on USB" + (" with UDID %s" % udid if udid else ""))
    if len(found) > 1:
        raise MuxError("more than one iPad on USB: say which with IPAD_UDID")
    s = _open()
    r = _message(s, {"MessageType": "Connect", "DeviceID": found[0]["id"], "PortNumber": socket.htons(port)})
    if r.get("Number") != 0:
        s.close()
        raise MuxError("the iPad refused port %d (usbmuxd result %s)" % (port, r.get("Number")))
    return s
