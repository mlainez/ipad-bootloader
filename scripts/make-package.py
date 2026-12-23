#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Assemble a device's ipad-bootloader package (.deb), without dpkg.

    make-package.py VERSION DEVICE APPLE OUT.deb [PROGRAMS]

DEVICE is a directory of devices/ (its device.conf names the package and the loader files);
PROGRAMS the directory with its iOS programs (default prebuilt/DEVICE, or what
scripts/build-ios wrote); APPLE the directory the installer derived Apple's patched loaders
into, at their install paths (devices/DEVICE/bootchain/derive.py). The package holds Apple's
code, so it is made on the user's computer and is not redistributed. Ownership is root,
timestamps are fixed, so the same inputs give the same package.
"""
import gzip
import io
import sys
import tarfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "host"))
from ipadkit import device as devices  # noqa: E402

MTIME = 1735689600  # fixed, so that the package is reproducible
CONTROL = """Package: {package}
Name: iPad bootloader for {name} ({model})
Version: {version}
Architecture: iphoneos-arm
Description: Makes iOS {ios} ({build}) on an {model} a headless boot loader: at boot it starts a Linux system from the flash (a menu when there are several), with an on-screen countdown (the Home button or ipad-hold over USB keeps iOS up), a failure counter, a rescue shell on the dock UART and SSH. Holds Apple's loaders, patched on the owner's computer: do not redistribute. Removing the package gives the home screen back. Experimental; no warranty.
Maintainer: ipad-bootloader project
Section: System
"""
CONFFILES = "/etc/ipad-bootloader.conf\n"
SCRIPTS = ("preinst", "postinst", "prerm", "postrm")


def tar_gz(entries):
    """entries: (path, mode, data, or None for a directory, or ("link", target))."""
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.GNU_FORMAT) as tar:
        for path, mode, data in entries:
            info = tarfile.TarInfo(path)
            info.mtime, info.mode, info.uid, info.gid = MTIME, mode, 0, 0
            info.uname, info.gname = "root", "wheel"
            if data is None:
                info.type = tarfile.DIRTYPE
                tar.addfile(info)
            elif isinstance(data, tuple):
                info.type, info.linkname = tarfile.SYMTYPE, data[1]
                tar.addfile(info)
            else:
                info.size = len(data)
                tar.addfile(info, io.BytesIO(data))
    out = io.BytesIO()
    with gzip.GzipFile(fileobj=out, mode="wb", mtime=MTIME, compresslevel=9) as gz:
        gz.write(raw.getvalue())
    return out.getvalue()


def ar(members):
    out = bytearray(b"!<arch>\n")
    for name, data in members:
        out += b"%-16s%-12d%-6d%-6d%-8s%-10d`\n" % (name.encode(), MTIME, 0, 0, b"100644", len(data))
        out += data
        if len(data) % 2:
            out += b"\n"
    return bytes(out)


def main(argv):
    if len(argv) not in (4, 5):
        sys.stderr.write(__doc__)
        return 2
    version, dev, apple, deb = argv[0], devices.load(argv[1]), Path(argv[2]), Path(argv[3])
    programs = Path(argv[4]) if len(argv) == 5 else Path(dev.prebuilt())
    local = apple / "usr" / "local" / "ipad-bootloader"
    device = Path(dev.dir)
    read = lambda path: path.read_bytes()
    files = [
        ("./", 0o755, None),
        ("./Library/", 0o755, None),
        ("./Library/LaunchDaemons/", 0o755, None),
        ("./Library/LaunchDaemons/local.ipad-bootloader.plist", 0o644, read(device / "local.ipad-bootloader.plist")),
        ("./Library/LaunchDaemons/local.ipad-bootloader.console.plist", 0o644,
         read(device / "local.ipad-bootloader.console.plist")),
        ("./Library/LaunchDaemons/local.ipad-bootloader.fastboot.plist", 0o644,
         read(device / "local.ipad-bootloader.fastboot.plist")),
        ("./etc/", 0o755, None),
        ("./etc/ipad-bootloader.conf", 0o644, read(device / "ipad-bootloader.conf")),
        ("./usr/", 0o755, None),
        ("./usr/bin/", 0o755, None),
        ("./usr/bin/ipad-boot", 0o755, ("link", "/usr/libexec/ipad-boot")),
        ("./usr/libexec/", 0o755, None),
        ("./usr/libexec/ipad-boot", 0o755, read(programs / "ipad-boot")),
        ("./usr/libexec/ipad-bootloader-helper", 0o755, read(programs / "ipad-bootloader-helper")),
        ("./usr/libexec/ipad-partition", 0o755, read(programs / "ipad-partition")),
        ("./usr/local/", 0o755, None),
        ("./usr/local/ipad-bootloader/", 0o755, None),
    ] + [
        ("./usr/local/ipad-bootloader/" + name, int(mode, 8), read(programs / name)) for name, mode in dev.loader_files
    ] + [
        ("./usr/local/ipad-bootloader/" + name, 0o644, read(local / name)) for name in dev.apple_files
    ] + [
        ("./usr/share/", 0o755, None),
        ("./usr/share/ipad-bootloader/", 0o755, None),
        ("./usr/share/ipad-bootloader/disable.list", 0o644, read(device / "disable.list")),
        ("./usr/share/ipad-bootloader/VERSION", 0o644, version.encode() + b"\n"),
        ("./usr/share/ipad-bootloader/COPYING", 0o644, read(ROOT / "LICENSE")),
    ]
    fields = dict(package=dev.package, name=dev.name, model=dev.model, ios=dev.ios, build=dev.build, version=version)
    control = [("./", 0o755, None), ("./control", 0o644, CONTROL.format(**fields).encode()),
               ("./conffiles", 0o644, CONFFILES.encode())]
    for script in SCRIPTS:
        control.append(("./" + script, 0o755, read(device / "debian" / script)))
    deb.parent.mkdir(parents=True, exist_ok=True)
    deb.write_bytes(ar([("debian-binary", b"2.0\n"), ("control.tar.gz", tar_gz(control)),
                        ("data.tar.gz", tar_gz(files))]))
    print("package: %s" % deb)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
