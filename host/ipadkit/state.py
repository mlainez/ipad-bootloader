# SPDX-License-Identifier: GPL-2.0-only
"""What the installer has done, per iPad (by UDID), on this computer:
~/.local/share/ipad-bootloader/UDID/ holds state.json, the recovery files and known_hosts."""
import json
import os

DATA = os.path.join(os.environ.get("XDG_DATA_HOME", os.path.expanduser("~/.local/share")), "ipad-bootloader")


class State:
    def __init__(self, udid):
        self.dir = os.path.join(DATA, udid)
        os.makedirs(self.dir, mode=0o700, exist_ok=True)
        self.path = os.path.join(self.dir, "state.json")
        try:
            with open(self.path) as f:
                self.d = json.load(f)
        except (OSError, ValueError):
            self.d = {}

    def get(self, key, default=None):
        return self.d.get(key, default)

    def set(self, key, value):
        self.d[key] = value
        tmp = self.path + ".new"
        with open(tmp, "w") as f:
            json.dump(self.d, f, indent=2, sort_keys=True)
        os.replace(tmp, self.path)

    def file(self, name):
        return os.path.join(self.dir, name)
