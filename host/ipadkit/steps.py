# SPDX-License-Identifier: GPL-2.0-only
"""The installer's steps. Each one checks first and reports what it found; anything that
changes the iPad is described, asked for and verified after. Nothing is written to the
iPad without a yes, except the small read-only tools the checks run, copied to
/var/root/.ipad-bootloader."""
import datetime
import hashlib
import json
import os
import re
import shlex
import subprocess
import sys
import time
import urllib.request

from . import REPO, device, flash, gpt, ipsw, parts, session, ui, usbmux

TOOLS = "/var/root/.ipad-bootloader"
# sshd_config is replaced only once sshd accepts the new one; sshd needs its full path for -t
ADD_HOST_KEY = """set -e
cd /etc/ssh
[ -f ssh_host_ed25519_key ] || ssh-keygen -q -t ed25519 -N '' -f ssh_host_ed25519_key
{ echo 'HostKey /etc/ssh/ssh_host_ed25519_key'; cat sshd_config; } > sshd_config.new
/usr/sbin/sshd -t -f sshd_config.new
[ -f sshd_config.ipad-bootloader ] || cp -p sshd_config sshd_config.ipad-bootloader
chmod 644 sshd_config.new
mv sshd_config.new sshd_config
"""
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
        self.dev = None                 # the device.Device, once step 1 knows it


def _kv(text):
    return dict(l.split("=", 1) for l in text.splitlines() if "=" in l)


def _sh(ctx, command, **kw):
    return ctx.s.text(command, **kw).strip()


HOLD_PORT = 6150                # devices/*/device.h: ipad-bootloader's countdown answers there


def restart(ctx, why):
    """iOS restarted and back over USB SSH. An ipad-bootloader already installed is held in
    iOS (as ipad-hold does), so that it does not start Linux."""
    autoboot = ctx.s.run("grep -qx 'enabled=yes' /etc/ipad-bootloader.conf", check=False).returncode == 0
    ui.info("Restarting the iPad (%s); it takes about a minute." % why)
    ctx.s.run("sync; (sleep 1; reboot) >/dev/null 2>&1 &", check=False)
    ctx.s.close()
    end = time.time() + 300
    if autoboot:
        # The countdown lasts seconds and SSH attempts take longer: hold first, then log in.
        # The running daemon answers the hold port too, so wait for iOS to leave USB.
        gone = time.time() + 60
        while time.time() < gone and _on_usb(ctx):
            time.sleep(0.5)
        while time.time() < end and not _hold(ctx):
            time.sleep(0.2)
        if time.time() >= end:
            ui.stop("the iPad's countdown did not answer within five minutes: it may have started Linux. "
                    "Bring it back to iOS (scripts/ipad-hold, then a restart) and run this again")
        ui.ok("the countdown was stopped: the iPad stays in iOS")
    else:
        time.sleep(20)
    while time.time() < end:
        if ctx.s.run("true", check=False, timeout=20).returncode == 0:
            ui.ok("the iPad is back")
            return
        time.sleep(2)
    ui.stop("the iPad did not come back over USB within five minutes; restart it by hand and run "
            "./install again")


def _on_usb(ctx):
    try:
        return any(d["udid"] == ctx.udid for d in usbmux.devices())
    except (usbmux.MuxError, OSError):
        return False


def _hold(ctx):
    """True once ipad-bootloader's countdown answers on HOLD_PORT (which stops it)"""
    try:
        s = usbmux.connect(HOLD_PORT, ctx.udid)
    except (usbmux.MuxError, OSError):
        return False
    try:
        s.settimeout(5)
        return bool(s.recv(256))
    except OSError:
        return False
    finally:
        s.close()


def _one(out, key, default=""):
    return out.get(key, [default])[-1]


def battery(ctx, ioreg):
    """stops below MIN_BATTERY % unless on external power"""
    found = _kv(_sh(ctx, "%s IOPMPowerSource" % ioreg, check=False))
    try:
        level = int(found["CurrentCapacity"]) * 100 // max(1, int(found["MaxCapacity"]))
    except (KeyError, ValueError):
        level = None
    external = found.get("ExternalConnected") == "true"
    ctx.facts.update(battery=level, charging=external)
    if level is None:
        ui.warn("the battery level could not be read")
    elif level < MIN_BATTERY and not external:
        ui.stop("the battery is at %d%%: charge it to %d%% or keep it on a charger" % (level, MIN_BATTERY))
    else:
        ui.ok("battery %s%%%s" % (level, ", on external power" if external else ""))


def attach(ctx, launcher=True):
    """for the tools run after ./install (./flash, ./partition): key login, a supported
    device, its flash, ipad-bootloader installed (when LAUNCHER), the battery. The ipad-ioreg
    path."""
    if not usbmux.available():
        ui.stop(usbmux.NOT_RUNNING)
    ctx.s.batch = True
    if ctx.s.run("true", check=False).returncode:
        ui.stop("this computer cannot log in to the iPad with its key: run ./install first")
    model, build = _sh(ctx, "sysctl -n hw.machine kern.osversion").split()
    ctx.dev = identify(model, build)
    ioreg = ctx.s.push(ctx.dev.prebuilt("ipad-ioreg"), TOOLS)
    why = flash.check(_sh(ctx, "%s IOFlashStorageDevice" % ioreg), ctx.dev)
    if why:
        ui.stop("this iPad's flash is not the supported one (%s)" % why)
    if launcher and ctx.s.run("test -x /usr/libexec/ipad-bootloader-helper", check=False).returncode:
        ui.stop("ipad-bootloader is not installed on this iPad: run ./install")
    ui.ok("%s (%s) on iOS %s, supported flash" % (ctx.dev.name, model, ctx.dev.ios))
    battery(ctx, ioreg)
    return ioreg


def one_ipad():
    """the UDID of the one iPad on USB (IPAD_UDID picks one of several)"""
    if not usbmux.available():
        ui.stop(usbmux.NOT_RUNNING)
    found = [d for d in usbmux.devices() if not os.environ.get("IPAD_UDID") or d["udid"] == os.environ["IPAD_UDID"]]
    if len(found) != 1:
        ui.stop("connect one iPad, in iOS (Home during the countdown, or scripts/ipad-hold); "
                "IPAD_UDID picks one of several")
    return found[0]["udid"]


# ---- step 1: connect and check ----------------------------------------------------------


def identify(model, build):
    """the device.Device for this model and iOS build; stops when none is supported"""
    dev = device.match(model, build)
    if not dev:
        ui.stop("this is a %s on build %s; ipad-bootloader supports %s" % (model, build, device.describe_supported()))
    return dev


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
    ctx.dev = identify(model, build)
    ui.ok("%s (%s) on iOS %s (%s)" % (ctx.dev.name, model, ctx.dev.ios, build))
    missing = [t for t in ("dpkg", "openssl", "dd", "df") if s.run("command -v %s" % t, check=False).returncode]
    if missing:
        ui.stop("the iPad lacks %s (from Cydia)" % ", ".join(missing))
    ui.ok("dpkg, openssl and dd are on the iPad")

    ioreg = s.push(ctx.dev.prebuilt("ipad-ioreg"), TOOLS)
    why = flash.check(_sh(ctx, "%s IOFlashStorageDevice" % ioreg), ctx.dev)
    if why:
        ui.stop("this iPad's flash is not the one ipad-bootloader supports (%s). Nothing was changed." % why)
    ui.ok("the flash is the supported one (devices/%s/flash_profile.h)" % ctx.dev.key)

    battery(ctx, ioreg)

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

    if s.run("grep -q '^HostKey .*/ssh_host_ed25519_key' /etc/ssh/sshd_config && "
             "test -f /etc/ssh/ssh_host_ed25519_key", check=False).returncode == 0:
        ui.ok("sshd has an ed25519 host key")
    else:
        ui.warn("sshd has only SHA-1 RSA and DSA host keys, which current SSH clients refuse")
        if ui.ask("Give sshd an ed25519 host key (checked with sshd -t before it is used)?", True):
            s.run(ADD_HOST_KEY)
            s.trust(s.text("cat /etc/ssh/ssh_host_ed25519_key.pub"))
            if s.run("true", check=False).returncode != 0:
                ui.stop("sshd has a new host key, but this computer cannot log in with it")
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
        dev = ctx.dev
        with urllib.request.urlopen("https://api.ipsw.me/v4/device/%s?type=ipsw" % dev.model, timeout=20) as r:
            firmwares = json.load(r).get("firmwares", [])
        signed = [f for f in firmwares if f.get("buildid") == dev.build and f.get("signed")]
        if signed:
            ui.ok("Apple still signs iOS %s for the %s: an iTunes restore can always return it to stock" %
                  (dev.ios, dev.model))
        else:
            ui.warn("Apple no longer signs iOS %s for the %s: a restore could not return to this version" %
                    (dev.ios, dev.model))
    except (OSError, ValueError) as e:
        ui.warn("whether Apple still signs iOS %s could not be checked (%s)" % (ctx.dev.ios, e))

    ui.info("The next steps change the iPad's storage. The way back is an iOS %s restore with\n"
            "iTunes, which erases it: back up anything you keep on it with iTunes first." % ctx.dev.ios)
    if not ctx.state.get("backup_confirmed"):
        if not ui.ask("Have you backed up what you keep on this iPad (or is there nothing to keep)?"):
            ui.stop("back up the iPad, then run ./install again: it resumes here")
        ctx.state.set("backup_confirmed", True)


# ---- step 3: Apple's boot files -----------------------------------------------------------


def apple_files(ctx):
    out = ctx.state.file("apple")
    want = ipsw.expected(ctx.dev)

    def present():
        for path, (size, digest) in want.items():
            p = os.path.join(out, path.lstrip("/"))
            if not os.path.isfile(p) or os.path.getsize(p) != size or \
                    hashlib.sha256(open(p, "rb").read()).hexdigest() != digest:
                return False
        return True

    if present():
        ui.ok("Apple's patched boot files are ready (%s, checked)" % ", ".join(ctx.dev.apple_files))
        return
    image = ipsw.find(ctx.dev, ctx.args.ipsw)
    if image:
        ui.ok("restore image: %s (Apple's SHA-1)" % image)
    else:
        ui.info("The boot needs Apple's loaders from its iOS %s restore image, from Apple's own\n"
                "server (%d MB). It stays on this computer, in %s." % (ctx.dev.ios, ipsw.size_mb(ctx.dev),
                                                                       ipsw.CACHE))
        if not ui.ask("Download it now?", True):
            ui.stop("give it with ./install --ipsw FILE, or let the installer download it")
        image = ipsw.download(ctx.dev)
        ui.ok("downloaded and checked: %s" % image)
    why = ipsw.derive(ctx.dev, image, out)
    expected = "devices/%s/bootchain/expected.txt" % ctx.dev.key
    if why or not present():
        ui.stop("deriving the boot files failed: %s" % (why or "they do not match " + expected))
    ui.ok("Apple's loaders patched for the boot, checked against " + expected)


# ---- step 4: the Linux partition -----------------------------------------------------------


def apply(ctx, tool, args, what):
    """ipad-partition ARGS --yes after a backup of the table; stops with what happened when it
    fails"""
    names = parts.backup(ctx)
    done, code = parts.run(ctx, tool, args + " --yes")
    if code:
        ui.bad("%s failed (%s): %s" % (what, parts.WRITE_STATUS.get(code, "exit status %d" % code),
                                        _one(done, "error")))
        if _one(done, "resized"):
            ui.warn("Data's filesystem was shrunk before the table write: ./partition grow-data gives the "
                    "space back")
        if code == 14:
            ui.warn("the table from before the write is saved in %s (%s)" % (ctx.state.dir, ", ".join(names)))
        ui.stop("run ./partition list to see the table as it is now")
    return done


def linux_partition(ctx):
    tool = parts.tool(ctx)
    t = parts.status(ctx, tool)
    linux = t.named("Linux")
    if linux:
        ui.ok("the Linux partition exists: %d MiB, %s" % (linux.mib, linux.device))
        ctx.state.set("linux_device", linux.device)
        return
    if t.pending:
        restart(ctx, "for iOS to see the partition table written before")
        return linux_partition(ctx)
    others = [p for p in t.partitions if p.n > 2]
    if others and not ctx.args.image:
        ui.ok("already on the flash, next to iOS:")
        ui.info("\n".join("%s, %d MiB, %s" % (p.name, p.mib, p.device) for p in others))
        if ui.ask("Use what is there, without adding a Linux partition?", True):
            return
    if _one(t.out, "error"):
        ui.stop("the partition table cannot be changed: %s" % _one(t.out, "error"))
    lo, hi, chunk = int(t.one("min_mib")), int(t.one("max_mib")), int(t.one("chunk_mib"))
    ui.ok("iOS Data: %s MiB, %s MiB free; it keeps %s MiB free whatever Linux takes" %
          (t.one("data_mib"), t.one("data_free_mib"), t.one("reserve_mib")))
    if hi < lo:
        ui.stop("there is not enough free space in iOS Data for a Linux partition (%d MiB at least, with %s MiB "
                "left to iOS): delete apps or media in iOS first" % (lo, t.one("reserve_mib")))
    ui.info("The Linux partition is taken from the end of iOS Data, without touching what Data holds:\n"
            "from %d to %d MiB, in steps of %d MiB." % (lo, hi, chunk))
    mib = ui.ask_number("Size of the Linux partition, in MiB?", lo, hi, chunk, hi)
    if mib is None:
        ui.stop("no size given")
    plan, code = parts.run(ctx, tool, "add Linux %d" % mib)
    if code:
        ui.stop("a %d MiB partition is not possible: %s" % (mib, _one(plan, "error", "exit status %d" % code)))
    before, after = _one(plan, "plan_data_mib").split()
    ui.ok("planned and checked, nothing written yet:")
    ui.info("iOS Data   %s MiB -> %s MiB (its files stay; only free space is given up)\n"
            "Linux      new, %d MiB (%s after the restart)" % (before, after, mib, _one(plan, "plan_device")))
    if not ui.ask("Shrink iOS Data and add the Linux partition now?"):
        ui.stop("nothing was changed; run ./install again when ready")
    apply(ctx, tool, "add Linux %d" % mib, "the partition step")
    ui.ok("iOS Data resized and the partition table written, read back as written")
    restart(ctx, "for iOS to see the new partition")
    linux = parts.status(ctx, tool).named("Linux")
    if not linux or linux.mib != mib:
        ui.stop("after the restart the Linux partition is not there as planned")
    ctx.state.set("linux_device", linux.device)
    ui.ok("the Linux partition is there: %d MiB, %s" % (mib, linux.device))


# ---- step 5: the launcher -----------------------------------------------------------------

def _version():
    return open(os.path.join(REPO, "VERSION")).read().strip()


def launcher(ctx):
    deb = ctx.state.file("%s_%s.deb" % (ctx.dev.package, _version()))
    p = subprocess.run([sys.executable, "-I", os.path.join(REPO, "scripts", "make-package.py"), _version(),
                        ctx.dev.key, ctx.state.file("apple"), deb],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if p.returncode:
        ui.stop("the package could not be made: %s" % p.stdout.decode(errors="replace").strip())
    digest = hashlib.sha256(open(deb, "rb").read()).hexdigest()
    installed = _sh(ctx, "dpkg-query -W -f '${Version}' %s 2>/dev/null" % ctx.dev.package, check=False)
    same = ctx.state.get("package_sha256") == digest and installed == _version()
    others = _sh(ctx, "dpkg-query -W -f '${Package} ' %s 2>/dev/null" % " ".join(ctx.dev.other_launchers),
                 check=False) if ctx.dev.other_launchers else ""
    if others:
        ui.ok("another Linux launcher is installed (%s): ipad-bootloader starts its system through it" %
                others.strip())
    if same:
        ui.ok("the ipad-bootloader package %s is installed" % installed)
    else:
        ui.info("The package holds the bootloader daemon (not turned on yet), the launcher\n"
                "(its loader and helper) and Apple's patched loaders from step 3. Installing it\n"
                "changes nothing at boot: iOS starts as before until step 8.")
        if not ui.ask("Install the ipad-bootloader package %s on the iPad?" % _version(), True):
            ui.stop("nothing was installed")
        remote = ctx.s.push(deb, TOOLS)
        r = ctx.s.run("dpkg -i --force-confold %s </dev/null 2>&1; status=$?; rm -f %s; exit $status" % (remote, remote), check=False,
                      timeout=600)
        if r.returncode:
            ui.stop("dpkg failed:\n%s" % r.stdout.decode(errors="replace")[-2000:])
        ctx.state.set("package_sha256", digest)
        ui.ok("installed")
    r = ctx.s.run("/usr/libexec/ipad-bootloader-helper check", check=False)
    out = r.stdout.decode(errors="replace").strip()
    if r.returncode == 78:
        ui.ok("the launcher's files and the device check out; step 6 looks for the Linux system")
    elif r.returncode == 0:
        ui.ok("the launcher's files, the device and the Linux system check out")
    else:
        ui.stop("the launcher does not check out (status %d): %s" % (r.returncode, out))


# ---- step 6: the Linux system -------------------------------------------------------------

EXT4_MAGIC_AT = 1024 + 56


def _image_check(path, partition_mib, name="Linux"):
    """None when PATH looks like an ext4 image that fits; else why not"""
    size = os.path.getsize(path)
    with open(path, "rb") as f:
        f.seek(EXT4_MAGIC_AT)
        magic = f.read(2)
    if magic != b"\x53\xef":
        return "it is not an ext4 filesystem image"
    if size % 4096:
        return "its size is not a whole number of 4 KiB blocks"
    if size > partition_mib << 20:
        return "it is %d MiB, larger than the %d MiB %s partition" % (size >> 20, partition_mib, name)
    return None


def write_system(ctx, image=None, ask=True, name="Linux"):
    """the ext4 image IMAGE (or --image) into the partition NAME, read back and checked; used by
    ./flash too"""
    image = image or ctx.args.image
    t = parts.status(ctx, parts.tool(ctx))
    p = t.named(name)
    if not p:
        ui.stop("there is no partition named %s (%s); ./partition lists them and adds one" %
                (name, ", ".join(q.name for q in t.partitions)))
    if p.n <= 2:
        ui.stop("%s is iOS's own partition; a Linux system goes into a partition of its own" % name)
    if t.pending:
        ui.stop("a partition table change waits for a restart: restart the iPad, then flash")
    device, mib = p.device, p.mib
    helper = "/usr/libexec/ipad-bootloader-helper check %d" % p.n
    have = ctx.s.run(helper, check=False).returncode == 0
    if not image:
        if have:
            ui.ok("the %s partition holds a Linux system the launcher can start" % name)
            return
        ui.stop("no Linux system yet. Make one from a build's output (docs/IMAGES.md), then come back:\n"
                "  scripts/make-image BUILD/output/images system.ext4\n"
                "  ./install --image system.ext4")
    why = _image_check(image, mib, name)
    if why:
        ui.stop("%s cannot go into the %s partition: %s" % (image, name, why))
    why = parts.in_use(ctx, p)
    if why:
        ui.stop("the %s partition cannot be written: %s" % (name, why))
    size = os.path.getsize(image)
    h = hashlib.sha256()
    with open(image, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    digest = h.hexdigest()
    ui.ok("%s: an ext4 image of %d MiB, for the %d MiB partition %s" % (image, size >> 20, mib, device))
    if have or p.fs not in ("empty", ""):
        ui.warn("the partition holds %s: writing replaces all of it" %
                ("a Linux system" if have else p.contents))
    if ask and not ui.ask("Write it into the %s partition now?" % name, not have and p.fs in ("empty", "")):
        ui.stop("nothing was written")

    def progress(sent, total):
        if sys.stdout.isatty():
            print("\r        %d of %d MiB" % (sent >> 20, total >> 20), end="", flush=True)
    r = ctx.s.stream("dd ibs=65536 obs=1048576 of=%s 2>&1" % device, image, progress)
    if sys.stdout.isatty():
        print()
    if r.returncode:
        ui.stop("writing failed: %s" % r.stdout.decode(errors="replace").strip())
    # a raw device reads only in whole blocks; the image is whole 4 KiB blocks
    block = 1 << 20 if size % (1 << 20) == 0 else 4096
    back = _sh(ctx, "dd if=%s bs=%d count=%d 2>/dev/null | openssl dgst -sha256" %
               (device, block, size // block)).split()[-1]
    if back != digest:
        ui.stop("the partition does not read back as the image: write it again")
    ui.ok("written and read back as the image (SHA-256 %s...)" % digest[:16])
    r = ctx.s.run(helper, check=False)
    if r.returncode:
        ui.stop("the launcher finds no Linux system it can start in it (status %d): %s\n"
                "The image needs /boot/payload.bin (docs/IMAGES.md)." %
                (r.returncode, r.stdout.decode(errors="replace").strip()))
    ui.ok("the launcher finds /boot/payload.bin and can start it")
    ctx.state.set("system_sha256", digest)


def startable(text):
    """[(partition number, title)] of the systems "ipad-boot systems" says can start"""
    return [(int(m.group(1)), m.group(2).strip())
            for m in re.finditer(r"^(\d+)  can start  (.{16})", text, re.M)]


def linux_system(ctx):
    if ctx.args.image or parts.status(ctx, parts.tool(ctx)).named("Linux"):
        ctx.state.set("system", None)
        return write_system(ctx)
    text = _sh(ctx, "ipad-boot systems", check=False)
    found = startable(text)
    if not found:
        ui.stop("no partition holds a system that can start:\n%s\n"
                "Install one (README.md), or run ./install --image system.ext4" % text)
    for n, title in found:
        ui.ok("%s, in partition %d, can start" % (title, n))
    ctx.state.set("system", found[0][0])
    ctx.state.set("system_sha256", "partition %d: %s" % found[0])


# ---- step 7: trial boot -------------------------------------------------------------------


def _gone_from_usb(ctx):
    try:
        return all(d["udid"] != ctx.udid for d in usbmux.devices())
    except usbmux.MuxError:
        return True


def trial_boot(ctx):
    if ctx.state.get("trial_ok") == ctx.state.get("system_sha256"):
        ui.ok("this Linux system already started once on this iPad")
        return
    ui.info("Linux starts now from the normal iOS, once: the screen goes dark, then Linux starts.\n"
            "Nothing is turned on at boot yet. To come back, restart the iPad from Linux (reboot),\n"
            "or hold Home and the Sleep button for 10 seconds; it returns to iOS as before.")
    if not ui.ask("Start Linux now?", True):
        ui.stop("not started; run ./install again when ready")
    n = ctx.state.get("system")
    r = ctx.s.run("ipad-boot boot %d" % n if n else "/usr/libexec/ipad-bootloader-helper boot", check=False)
    if r.returncode:
        ui.stop("the launcher did not start Linux (status %d): %s" % (r.returncode,
                                                                    r.stdout.decode(errors="replace").strip()))
    ctx.s.close()
    end = time.time() + 180
    while time.time() < end and not _gone_from_usb(ctx):
        time.sleep(2)
    if not _gone_from_usb(ctx):
        ui.stop("iOS did not hand over to Linux within three minutes (see /var/log/ipad-bootloader-helper.log "
                "on the iPad)")
    ui.ok("iOS handed over: the iPad left USB as iOS")
    if not ui.ask("Did Linux start on the iPad's screen? Answer once you have seen it", True):
        ui.stop("Linux did not start: restart the iPad (Home and Sleep, 10 seconds) and look at the system "
                "image (docs/IMAGES.md)")
    ui.info("Now restart the iPad from Linux (reboot), or hold Home and Sleep for 10 seconds.\n"
            "Waiting for iOS to come back on USB...")
    end = time.time() + 900
    why = b""
    while time.time() < end:
        if not _gone_from_usb(ctx):
            r = ctx.s.run("true", check=False, timeout=20)
            if r.returncode == 0:
                break
            why = r.stderr
            if b"Host key verification failed" in why:
                ui.stop("iOS is back on USB, but SSH refuses its host key: %s" % why.decode(errors="replace").strip())
        time.sleep(3)
    else:
        ui.stop("iOS did not come back within 15 minutes; run ./install again once it has. %s" %
                why.decode(errors="replace").strip())
    ui.ok("iOS is back")
    ctx.state.set("trial_ok", ctx.state.get("system_sha256"))


# ---- step 8: bootloader mode --------------------------------------------------------------


def bootloader_mode(ctx):
    status = _sh(ctx, "ipad-boot status | head -1", check=False)
    if "enabled=yes" in status:
        ui.ok("bootloader mode is on")
        return
    ui.info("From the next restart, iOS starts without its home screen (SpringBoard and the services\n"
            "listed in /usr/share/ipad-bootloader/disable.list stay off), shows a 5 second countdown,\n"
            "then starts Linux. To stay in iOS: press Home during the countdown, or run\n"
            "scripts/ipad-hold on a computer connected by USB. scripts/ipad-ssh then opens a shell\n"
            "over USB. The home screen comes back with: ipad-boot disable (or removing the package).")
    if not ui.ask("Turn iOS into the bootloader now?"):
        ui.stop("not turned on; run ./install again when ready")
    r = ctx.s.run("ipad-boot enable", check=False, timeout=300)
    if r.returncode:
        ui.stop("ipad-boot enable failed: %s" % r.stdout.decode(errors="replace").strip())
    if "enabled=yes" not in _sh(ctx, "ipad-boot status | head -1", check=False):
        ui.stop("bootloader mode does not read as on")
    ui.ok("bootloader mode is on")
    if ui.ask("Restart the iPad now, to see it?", True):
        ui.info("Restarting; the countdown appears in about a minute, then Linux starts.")
        ctx.s.run("sync; (sleep 1; reboot) >/dev/null 2>&1 &", check=False)


STEPS = [("Connect and check the iPad", connect),
         ("Save what a recovery needs", recovery),
         ("Prepare Apple's boot files", apple_files),
         ("Make the Linux partition", linux_partition),
         ("Install the launcher", launcher),
         ("Write the Linux system", linux_system),
         ("Trial boot of Linux", trial_boot),
         ("Turn iOS into the bootloader", bootloader_mode)]
LATER = []
