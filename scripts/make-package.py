#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Assemble the ipad-bootloader-ipad1 package (.deb), without dpkg.

    make-package.py VERSION PROGRAMS OUT.deb

PROGRAMS is a directory with ipad-boot (prebuilt, or what scripts/build-ios
wrote). Ownership is root, timestamps are fixed, so the same inputs give the
same package. Adapted from nerves_system_ipad1_1's scripts/make-package.py.
"""
import gzip
import io
import sys
import tarfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MTIME = 1735689600  # fixed, so that the package is reproducible
CONTROL = """Package: local.ipad-bootloader.ipad1
Name: iPad bootloader for iPad 1 (iPad1,1)
Version: {version}
Architecture: iphoneos-arm
Description: Makes iOS 5.1.1 (9B206) on an iPad1,1 (K48AP) a headless boot loader: at boot it starts Linux through the installed launcher, with an on-screen countdown (the Home button or ipad-hold over USB keeps iOS up), a failure counter, a rescue shell on the dock UART and SSH. Removing the package gives the home screen back. Experimental; no warranty.
Maintainer: ipad-bootloader project
Section: System
Depends: local.nerves.ipad1 | local.ipad1.buildroot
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
    if len(argv) != 3:
        sys.stderr.write(__doc__)
        return 2
    version, programs, deb = argv[0], Path(argv[1]), Path(argv[2])
    device = ROOT / "ipad1"
    read = lambda path: path.read_bytes()
    files = [
        ("./", 0o755, None),
        ("./Library/", 0o755, None),
        ("./Library/LaunchDaemons/", 0o755, None),
        ("./Library/LaunchDaemons/local.ipad-bootloader.plist", 0o644, read(device / "local.ipad-bootloader.plist")),
        ("./Library/LaunchDaemons/local.ipad-bootloader.console.plist", 0o644,
         read(device / "local.ipad-bootloader.console.plist")),
        ("./etc/", 0o755, None),
        ("./etc/ipad-bootloader.conf", 0o644, read(device / "ipad-bootloader.conf")),
        ("./usr/", 0o755, None),
        ("./usr/bin/", 0o755, None),
        ("./usr/bin/ipad-boot", 0o755, ("link", "/usr/libexec/ipad-boot")),
        ("./usr/libexec/", 0o755, None),
        ("./usr/libexec/ipad-boot", 0o755, read(programs / "ipad-boot")),
        ("./usr/share/", 0o755, None),
        ("./usr/share/ipad-bootloader/", 0o755, None),
        ("./usr/share/ipad-bootloader/disable.list", 0o644, read(device / "disable.list")),
        ("./usr/share/ipad-bootloader/COPYING", 0o644, read(ROOT / "LICENSE")),
    ]
    control = [("./", 0o755, None), ("./control", 0o644, CONTROL.format(version=version).encode()),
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
