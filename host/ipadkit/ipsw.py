# SPDX-License-Identifier: GPL-2.0-only
"""Apple's iPad1,1 iOS 5.1.1 restore image, and the boot files derived from it on this
computer (ios/bootchain/derive.py). They hold Apple's code: they stay on this computer and
on the user's iPad, and are never put in the repository."""
import hashlib
import os
import subprocess
import sys
import urllib.request

from . import REPO

NAME = "iPad1,1_5.1.1_9B206_Restore.ipsw"
URL = "https://secure-appldnld.apple.com/iOS5.1.1/041-4292.02120427.Tkk0d/" + NAME
SHA1 = "ad9b607439250f2337fe132890dadc4c487beca8"
SIZE_MB = 760
CACHE = os.path.join(os.environ.get("XDG_CACHE_HOME", os.path.expanduser("~/.cache")), "ipad-bootloader")


def sha1(path):
    h = hashlib.sha1()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def find(given=None):
    """The restore image: GIVEN, else the cached one, if it has Apple's SHA-1; or None."""
    for path in ([given] if given else []) + [os.path.join(CACHE, NAME)]:
        if path and os.path.isfile(path) and sha1(path) == SHA1:
            return path
    return None


def download():
    """Apple's restore image into the cache, resumed if interrupted, checked; its path."""
    os.makedirs(CACHE, exist_ok=True)
    final, part = os.path.join(CACHE, NAME), os.path.join(CACHE, NAME + ".part")
    have = os.path.getsize(part) if os.path.exists(part) else 0
    req = urllib.request.Request(URL, headers={"Range": "bytes=%d-" % have} if have else {})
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
    if sha1(part) != SHA1:
        os.remove(part)
        raise RuntimeError("the download does not have Apple's SHA-1; it was deleted")
    os.replace(part, final)
    return final


def expected():
    """{install path: (size, sha256)} of the derived files (ios/bootchain/expected.txt)."""
    out = {}
    for line in open(os.path.join(REPO, "ios", "bootchain", "expected.txt")):
        if line.strip() and not line.startswith("#"):
            path, size, digest = line.split()
            out[path] = (int(size), digest)
    return out


def derive(ipsw, out):
    """The patched iBSS and iBEC under OUT at their install paths, checked by derive.py
    against expected.txt. None, or why it failed."""
    p = subprocess.run([sys.executable, "-I", os.path.join(REPO, "ios", "bootchain", "derive.py"), ipsw,
                        os.path.join(REPO, "prebuilt"), out], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    return None if p.returncode == 0 else p.stdout.decode(errors="replace").strip()
