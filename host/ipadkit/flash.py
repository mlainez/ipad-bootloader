# SPDX-License-Identifier: GPL-2.0-only
"""The flash ipad-bootloader supports, checked against what iOS reports in its
IOFlashStorageDevice entry (ios/lib/flash_profile.h holds the profile, which the iOS-side
programs check too): every line of the profile must appear, exactly, in iOS's text."""
import os
import re

from . import REPO

PROFILE_H = os.path.join(REPO, "ios", "lib", "flash_profile.h")


def profile():
    """The profile's "key=value" lines."""
    text = open(PROFILE_H).read()
    return re.findall(r'"([^"\\]+)\\n"', text)


def check(have):
    """None when HAVE (iOS's "key=value" text) matches the profile; else why not."""
    lines = set(have.splitlines())
    values = dict(l.split("=", 1) for l in lines if "=" in l)
    for want in profile():
        if want not in lines:
            key = want.split("=", 1)[0]
            return "%s is %s here, %s supported" % (key, values.get(key, "missing"), want.split("=", 1)[1])
    return None
