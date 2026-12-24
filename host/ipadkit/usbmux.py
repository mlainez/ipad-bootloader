# SPDX-License-Identifier: GPL-2.0-only
"""The iPad's TCP-over-USB, through usbmuxd (built into macOS; on Linux, the usbmuxd package).

usbmuxd's protocol: 16-byte little-endian header (length, version 1, type 8 = plist, tag),
then an XML plist. "ListDevices" lists what is attached; "Connect" turns the socket into a
TCP connection to a port of a device (the port in network byte order). iOS needs no pairing
for this.
"""
import glob
import os
import plistlib
import socket
import struct

SOCKET = os.environ.get("USBMUXD_SOCKET_ADDRESS", "/var/run/usbmuxd")
# Inside a toolbox or distrobox container, the host's usbmuxd is under /run/host.
SOCKETS = [SOCKET] if "USBMUXD_SOCKET_ADDRESS" in os.environ else [SOCKET, "/run/host/run/usbmuxd"]
SYSFS = "/sys/bus/usb/devices"
LOCKDOWN_PORT = 62078
PROBE_SECONDS = 2    # an iPad asleep in iOS takes usbmuxd's connection and does not answer
MAX_ID = 64     # usbmuxd numbers devices from 1, and starts again when the last one leaves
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


def _apple_on_usb():
    """The {serial: product ID} of Apple's mobile devices on USB, from Linux's sysfs."""
    found = {}
    for path in glob.glob(SYSFS + "/*/idVendor"):
        here = os.path.dirname(path)
        try:
            with open(path) as v, open(here + "/idProduct") as p, open(here + "/serial") as s:
                vendor, product, serial = v.read().strip(), int(p.read(), 16), s.read().strip()
        except (OSError, ValueError):
            continue
        if vendor == "05ac" and 0x1290 <= product <= 0x12AF and serial:
            found[serial] = product
    return found


def _answers(device_id):
    """True when usbmuxd reaches lockdownd, which every iOS device runs, on DEVICE_ID."""
    s = _open()
    try:
        s.settimeout(PROBE_SECONDS)
        return _message(s, {"MessageType": "Connect", "DeviceID": device_id,
                            "PortNumber": socket.htons(LOCKDOWN_PORT)}).get("Number") == 0
    except TimeoutError:
        return False
    finally:
        s.close()


def _unlisted(listed):
    """The device usbmuxd serves without listing it. It hides a paired device whose TLS session
    fails, which is every paired iOS 5 device where OpenSSL refuses its old TLS. An unpaired
    client cannot ask a device for its UDID, so this answers only when one device is missing
    from the list and one unlisted number answers."""
    known = {d["udid"] for d in listed}
    missing = [(u, p) for u, p in _apple_on_usb().items() if u not in known]
    if len(missing) != 1:
        return []
    ids = {d["id"] for d in listed}
    found = [n for n in range(1, MAX_ID + 1) if n not in ids and _answers(n)]
    if len(found) != 1:
        return []
    return [{"id": found[0], "udid": missing[0][0], "product_id": missing[0][1]}]


def devices(udid=None):
    """The devices attached over USB: [{'id': n, 'udid': ..., 'product_id': ...}]. With UDID, only
    that one, found without a look for hidden ones when usbmuxd lists it."""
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
    if udid and any(d["udid"] == udid for d in out):
        return [d for d in out if d["udid"] == udid]
    out += _unlisted(out)
    return [d for d in out if not udid or d["udid"] == udid]


def connect(port, udid=None):
    """A socket connected to TCP PORT of the device UDID (or the only one attached)."""
    found = devices(udid)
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
