# SPDX-License-Identifier: GPL-2.0-only
"""The installer's steps. Each one checks first and reports what it found; anything that
changes the iPad is described, asked for and verified after. Nothing is written to the
iPad without a yes, except the small read-only tools the checks run, copied to
/var/root/.ipad-bootloader."""
import datetime
import json
import os
import shlex
import urllib.request

from . import BUILD, DEVICE, IOS, REPO, flash, gpt, ipsw, session, ui, usbmux

TOOLS = "/var/root/.ipad-bootloader"
ALPINE = "/smx7MYTQIi2M"        # the DES hash of "alpine", the jailbreak's root password
MIN_BATTERY = 50
DATA_RESERVE_MB = 1024          # what iOS Data keeps free whatever the Linux partition takes


class Context:
    def __init__(self, udid, state, args):
        self.udid = udid
        self.state = state
        self.args = args
        self.s = session.Session(udid, state.file("known_hosts"))
        self.facts = {}


def _kv(text):
    return dict(l.split("=", 1) for l in text.splitlines() if "=" in l)


def _sh(ctx, command, **kw):
    return ctx.s.text(command, **kw).strip()


# ---- step 1: connect and check ----------------------------------------------------------


def connect(ctx):
    s = ctx.s
    session.ensure_key()
    try:
        banner = usbmux.connect(22, ctx.udid)
        banner.settimeout(10)
        first = banner.recv(64)
        banner.close()
    except (usbmux.MuxError, OSError) as e:
        ui.stop("no SSH server answers on the iPad over USB (%s). Install OpenSSH from Cydia." % e)
    if not first.startswith(b"SSH-"):
        ui.stop("port 22 on the iPad is not an SSH server")
    ui.ok("SSH server on the iPad, over USB: %s" % first.decode(errors="replace").strip())
    s.batch = True
    if s.run("true", check=False).returncode != 0:
        s.batch = False
        ui.warn("this computer's key is not accepted yet: ssh asks for the iPad's root password")
        ui.info("(the jailbreak's default is alpine; it is asked once for this session)")
        if s.run("true", check=False, timeout=300).returncode != 0:
            ui.stop("could not log in to the iPad as root")
    ui.ok("logged in as root")

    model, build = _sh(ctx, "sysctl -n hw.machine kern.osversion").split()
    ctx.facts.update(model=model, build=build)
    if (model, build) != (DEVICE, BUILD):
        ui.stop("this is a %s on build %s; ipad-bootloader supports the %s on iOS %s (%s) only"
                % (model, build, DEVICE, IOS, BUILD))
    ui.ok("%s on iOS %s (%s)" % (model, IOS, build))
    missing = [t for t in ("dpkg", "openssl", "dd", "df") if s.run("command -v %s" % t, check=False).returncode]
    if missing:
        ui.stop("the iPad lacks %s (from Cydia)" % ", ".join(missing))
    ui.ok("dpkg, openssl and dd are on the iPad")

    ioreg = s.push(os.path.join(REPO, "prebuilt", "ipad-ioreg"), TOOLS)
    why = flash.check(_sh(ctx, "%s IOFlashStorageDevice" % ioreg))
    if why:
        ui.stop("this iPad's flash is not the one ipad-bootloader supports (%s). Nothing was changed." % why)
    ui.ok("the flash is the supported Micron NAND (checked against ios/lib/flash_profile.h)")

    battery = _kv(_sh(ctx, "%s IOPMPowerSource" % ioreg, check=False))
    try:
        level = int(battery["CurrentCapacity"]) * 100 // max(1, int(battery["MaxCapacity"]))
    except (KeyError, ValueError):
        level = None
    external = battery.get("ExternalConnected") == "true"
    ctx.facts.update(battery=level, charging=external)
    if level is None:
        ui.warn("the battery level could not be read")
    elif level < MIN_BATTERY and not external:
        ui.stop("the battery is at %d%%: charge it to %d%% or keep it on a charger" % (level, MIN_BATTERY))
    else:
        ui.ok("battery %s%%%s" % (level, ", on external power" if external else ""))

    df = _sh(ctx, "df -k /private/var | tail -n 1").split()
    data_free = int(df[3]) >> 10
    ctx.facts["data_free_mb"] = data_free
    ui.ok("iOS Data partition: %d MiB free" % data_free)

    # changes this step offers, each checked first
    key = open(session.KEY + ".pub").read().strip()
    keyed = s.run("grep -qF %s /var/root/.ssh/authorized_keys" % shlex.quote(key.split()[1]),
                  check=False).returncode == 0
    if keyed:
        ui.ok("this computer's key is accepted")
    elif ui.ask("Let this computer log in to the iPad with its own key from now on (no password)?", True):
        s.run("mkdir -p /var/root/.ssh && chmod 700 /var/root/.ssh && cat >> /var/root/.ssh/authorized_keys && "
              "chmod 600 /var/root/.ssh/authorized_keys", data=(key + "\n").encode())
        s.close()
        s.batch = True
        if s.run("true", check=False).returncode != 0:
            ui.stop("the key was added but is not accepted")
        ui.ok("this computer's key is accepted")

    if s.run("test -f /etc/ssh/ssh_host_ed25519_key", check=False).returncode == 0:
        ui.ok("sshd has an ed25519 host key")
    else:
        ui.warn("sshd has only SHA-1 RSA and DSA host keys, which current SSH clients refuse")
        if ui.ask("Give sshd an ed25519 host key (checked with sshd -t before it is used)?", True):
            conf = "/etc/ssh/sshd_config"
            s.run("ssh-keygen -q -t ed25519 -N '' -f /etc/ssh/ssh_host_ed25519_key && "
                  "{ echo 'HostKey /etc/ssh/ssh_host_ed25519_key'; cat %s; } > %s.new && sshd -t -f %s.new && "
                  "{ [ -f %s.ipad-bootloader ] || cp -p %s %s.ipad-bootloader; } && chmod 644 %s.new && "
                  "mv %s.new %s" % ((conf,) * 11))
            ui.ok("sshd has an ed25519 host key (the original config is kept as sshd_config.ipad-bootloader)")

    hashed = _sh(ctx, "awk -F: '$1 == \"root\" { print $2 }' /etc/master.passwd", check=False)
    if hashed == ALPINE:
        ui.warn("the root password is still the jailbreak's default (alpine), known to everyone")
        if ui.ask("Change it now (passwd asks for the new one)?", True):
            if s.interactive("passwd root") != 0:
                ui.warn("the password was not changed")
            else:
                ui.ok("root password changed")
    else:
        ui.ok("the root password is not the default")


# ---- step 2: recovery data ---------------------------------------------------------------


def recovery(ctx):
    s = ctx.s
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    raw = s.run("dd if=/dev/rdisk0s1 bs=4096 count=40 2>/dev/null").stdout
    try:
        table = gpt.parse(raw)
    except gpt.GptError as e:
        ui.stop("the partition table on /dev/rdisk0s1 does not read as expected (%s)" % e)
    ctx.facts["gpt"] = table
    ui.ok("partition table read:")
    ui.info("\n".join(gpt.describe(table)))
    lwvm = s.run("dd if=/dev/rdisk0 bs=4096 count=1 2>/dev/null", check=False).stdout
    if len(lwvm) != 4096:
        ui.warn("the LwVM header could not be read from /dev/rdisk0")
    files = {"gpt-%s.bin" % stamp: raw, "lwvm-%s.bin" % stamp: lwvm,
             "facts-%s.json" % stamp: json.dumps(ctx.facts, indent=2, default=str).encode()}
    for name, data in files.items():
        if data:
            with open(ctx.state.file(name), "wb") as f:
                f.write(data)
    ui.ok("saved on this computer, in %s:" % ctx.state.dir)
    ui.info("\n".join(n for n, d in files.items() if d))

    try:
        with urllib.request.urlopen("https://api.ipsw.me/v4/device/%s?type=ipsw" % DEVICE, timeout=20) as r:
            firmwares = json.load(r).get("firmwares", [])
        signed = [f for f in firmwares if f.get("buildid") == BUILD and f.get("signed")]
        if signed:
            ui.ok("Apple still signs iOS %s for the %s: an iTunes restore can always return it to stock" %
                  (IOS, DEVICE))
        else:
            ui.warn("Apple no longer signs iOS %s for the %s: a restore could not return to this version" %
                    (IOS, DEVICE))
    except (OSError, ValueError) as e:
        ui.warn("whether Apple still signs iOS %s could not be checked (%s)" % (IOS, e))

    ui.info("The next steps change the iPad's storage. The way back is an iOS %s restore with\n"
            "iTunes, which erases it: back up anything you keep on it with iTunes first." % IOS)
    if not ctx.state.get("backup_confirmed"):
        if not ui.ask("Have you backed up what you keep on this iPad (or is there nothing to keep)?"):
            ui.stop("back up the iPad, then run ./install again: it resumes here")
        ctx.state.set("backup_confirmed", True)


# ---- step 3: Apple's boot files -----------------------------------------------------------


def apple_files(ctx):
    out = ctx.state.file("apple")
    want = ipsw.expected()

    def present():
        import hashlib
        for path, (size, digest) in want.items():
            p = os.path.join(out, path.lstrip("/"))
            if not os.path.isfile(p) or os.path.getsize(p) != size or \
                    hashlib.sha256(open(p, "rb").read()).hexdigest() != digest:
                return False
        return True

    if present():
        ui.ok("Apple's patched boot files are ready (iBSS and iBEC, checked)")
        return
    image = ipsw.find(ctx.args.ipsw)
    if image:
        ui.ok("restore image: %s (Apple's SHA-1)" % image)
    else:
        ui.info("The iBSS and iBEC the boot needs come from Apple's iOS %s restore image, from\n"
                "Apple's own server (%d MB). It stays on this computer, in %s." % (IOS, ipsw.SIZE_MB, ipsw.CACHE))
        if not ui.ask("Download it now?", True):
            ui.stop("give it with ./install --ipsw FILE, or let the installer download it")
        image = ipsw.download()
        ui.ok("downloaded and checked: %s" % image)
    why = ipsw.derive(image, out)
    if why or not present():
        ui.stop("deriving the boot files failed: %s" % (why or "they do not match ios/bootchain/expected.txt"))
    ui.ok("Apple's iBSS and iBEC patched for the boot, checked against ios/bootchain/expected.txt")


STEPS = [("Connect and check the iPad", connect),
         ("Save what a recovery needs", recovery),
         ("Prepare Apple's boot files", apple_files)]
LATER = ["Make the Linux partition", "Install the launcher", "Trial boot of Linux",
         "Turn iOS into the bootloader"]
