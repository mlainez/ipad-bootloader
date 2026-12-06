# SPDX-License-Identifier: GPL-2.0-only
"""The flash ipad-bootloader supports, checked against what iOS reports in its
IOFlashStorageDevice entry (devices/<device>/flash_profile.h holds the profile, which the
iOS-side programs check too): every line of the profile must appear, exactly, in iOS's text."""
import re


def profile(device):
    """The profile's "key=value" lines."""
    text = open(device.path("flash_profile.h")).read()
    return re.findall(r'"([^"\\]+)\\n"', text)


def check(have, device):
    """None when HAVE (iOS's "key=value" text) matches DEVICE's profile; else why not."""
    lines = set(have.splitlines())
    values = dict(l.split("=", 1) for l in lines if "=" in l)
    for want in profile(device):
        if want not in lines:
            key = want.split("=", 1)[0]
            return "%s is %s here, %s supported" % (key, values.get(key, "missing"), want.split("=", 1)[1])
    return None
