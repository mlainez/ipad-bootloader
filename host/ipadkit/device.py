# SPDX-License-Identifier: GPL-2.0-only
"""The supported devices: one directory of devices/ each, described by its device.conf
(key=value, shell-quoted values allowed), with that device's iOS-side files next to it and
its programs in prebuilt/<directory>."""
import os
import shlex

from . import REPO

DEVICES = os.path.join(REPO, "devices")


class Device:
    def __init__(self, key, conf):
        self.key = key                        # its directory name, e.g. ipad1_1
        self.conf = conf
        self.name = conf["name"]              # e.g. "iPad 1"
        self.model = conf["model"]            # hw.machine, e.g. iPad1,1
        self.build = conf["build"]            # kern.osversion, e.g. 9B206
        self.ios = conf["ios"]                # e.g. 5.1.1
        self.package = conf["package"]
        self.dir = os.path.join(DEVICES, key)
        self.loader_files = [tuple(f.split(":")) for f in conf.get("loader_files", "").split()]
        self.apple_files = conf.get("apple_files", "").split()
        self.other_launchers = conf.get("other_launchers", "").split()

    def path(self, *parts):
        """a file of the device's directory"""
        return os.path.join(self.dir, *parts)

    def prebuilt(self, *parts):
        """a file of the device's prebuilt programs"""
        return os.path.join(REPO, "prebuilt", self.key, *parts)

    def __repr__(self):
        return "Device(%s: %s on iOS %s, %s)" % (self.key, self.model, self.ios, self.build)


def parse(text):
    conf = {}
    for line in text.splitlines():
        line = line.strip()
        if line and not line.startswith("#") and "=" in line:
            key, value = line.split("=", 1)
            words = shlex.split(value)
            conf[key.strip()] = " ".join(words)
    return conf


def load(key):
    with open(os.path.join(DEVICES, key, "device.conf")) as f:
        return Device(key, parse(f.read()))


def supported():
    """every device with a device.conf, in name order"""
    return [load(k) for k in sorted(os.listdir(DEVICES)) if os.path.isfile(os.path.join(DEVICES, k, "device.conf"))]


def match(model, build):
    """the device for this hw.machine and kern.osversion, or None"""
    for d in supported():
        if (d.model, d.build) == (model, build):
            return d
    return None


def describe_supported():
    return ", ".join("%s (%s) on iOS %s (%s)" % (d.name, d.model, d.ios, d.build) for d in supported())
