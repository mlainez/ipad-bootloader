# SPDX-License-Identifier: GPL-2.0-only
"""Apple's restore image of a device's iOS (device.conf: ipsw_*), and the boot files derived
from it on this computer (devices/<device>/bootchain/derive.py). They hold Apple's code: they
stay on this computer and on the user's iPad, and are never put in the repository."""
import hashlib
import os
import subprocess
import sys
import urllib.request

CACHE = os.path.join(os.environ.get("XDG_CACHE_HOME", os.path.expanduser("~/.cache")), "ipad-bootloader")


def sha1(path):
    h = hashlib.sha1()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def size_mb(device):
    return int(device.conf["ipsw_mb"])


def find(device, given=None):
    """The restore image: GIVEN, else the cached one, if it has Apple's SHA-1; or None."""
    for path in ([given] if given else []) + [os.path.join(CACHE, device.conf["ipsw_name"])]:
        if path and os.path.isfile(path) and sha1(path) == device.conf["ipsw_sha1"]:
            return path
    return None


def download(device):
    """Apple's restore image into the cache, resumed if interrupted, checked; its path."""
    name = device.conf["ipsw_name"]
    os.makedirs(CACHE, exist_ok=True)
    final, part = os.path.join(CACHE, name), os.path.join(CACHE, name + ".part")
    have = os.path.getsize(part) if os.path.exists(part) else 0
    req = urllib.request.Request(device.conf["ipsw_url"], headers={"Range": "bytes=%d-" % have} if have else {})
    with urllib.request.urlopen(req, timeout=60) as r, open(part, "ab" if have and r.status == 206 else "wb") as f:
        total = have + int(r.headers.get("Content-Length", 0))
        done = have if r.status == 206 else 0
        while True:
            block = r.read(1 << 20)
            if not block:
                break
            f.write(block)
            done += len(block)
            if sys.stdout.isatty() and total:
                print("\r        %d of %d MB" % (done >> 20, total >> 20), end="", flush=True)
    if sys.stdout.isatty():
        print()
    if sha1(part) != device.conf["ipsw_sha1"]:
        os.remove(part)
        raise RuntimeError("the download does not have Apple's SHA-1; it was deleted")
    os.replace(part, final)
    return final


def expected(device):
    """{install path: (size, sha256)} of the derived files (bootchain/expected.txt)."""
    out = {}
    for line in open(device.path("bootchain", "expected.txt")):
        if line.strip() and not line.startswith("#"):
            path, size, digest = line.split()
            out[path] = (int(size), digest)
    return out


def derive(device, ipsw, out):
    """Apple's patched loaders under OUT at their install paths, checked by the device's
    derive.py against its expected.txt. None, or why it failed."""
    p = subprocess.run([sys.executable, "-I", device.path("bootchain", "derive.py"), ipsw, device.prebuilt(), out],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    return None if p.returncode == 0 else p.stdout.decode(errors="replace").strip()
