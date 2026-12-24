# SPDX-License-Identifier: GPL-2.0-only
"""SSH to the iPad's iOS over USB (usbmux), as root.

The installer's own key (~/.config/ipad-bootloader/id_ed25519) is used once the iPad accepts
it; until then ssh asks for the root password, once per session (a control connection keeps
it). iOS 5's sshd signs with SHA-1 RSA keys until it has an ed25519 one, which current clients
refuse by default: ssh is told to accept them (and Fedora's OpenSSL told to allow SHA-1
signatures) only for this connection.
"""
import hashlib
import os
import shlex
import subprocess
import tempfile

from . import REPO

CONFIG = os.path.join(os.environ.get("XDG_CONFIG_HOME", os.path.expanduser("~/.config")), "ipad-bootloader")
KEY = os.path.join(CONFIG, "id_ed25519")


class SessionError(Exception):
    pass


def ensure_key():
    """The installer's SSH key, made once; its public line."""
    if not os.path.exists(KEY):
        os.makedirs(CONFIG, mode=0o700, exist_ok=True)
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "ipad-bootloader", "-f", KEY],
                       check=True)
    with open(KEY + ".pub") as f:
        return f.read().strip()


class Session:
    def __init__(self, udid, known_hosts):
        self.udid = udid
        self.known_hosts = known_hosts
        self._dir = tempfile.mkdtemp(prefix="ipad-bootloader-")
        self.env = dict(os.environ, OPENSSL_ENABLE_SHA1_SIGNATURES="1", IPAD_UDID=udid)
        self.batch = False

    def _ssh(self):
        proxy = "%s -I %s 22" % (shlex.quote(os.environ.get("PYTHON", "python3")),
                                  shlex.quote(os.path.join(REPO, "scripts", "usbmux-connect")))
        return ["ssh", "-T", "-i", KEY, "-o", "IdentitiesOnly=yes",
                "-o", "ProxyCommand=" + proxy,
                "-o", "HostKeyAlias=ipad-" + self.udid,
                "-o", "UserKnownHostsFile=" + self.known_hosts, "-o", "StrictHostKeyChecking=accept-new",
                "-o", "HostKeyAlgorithms=ssh-ed25519,ssh-rsa,rsa-sha2-256,rsa-sha2-512",
                "-o", "PubkeyAcceptedAlgorithms=+ssh-rsa",
                "-o", "ControlMaster=auto", "-o", "ControlPath=" + os.path.join(self._dir, "cm"),
                "-o", "ControlPersist=300", "-o", "ConnectTimeout=15",
                "-o", "BatchMode=" + ("yes" if self.batch else "no"),
                "root@ipad"]

    def run(self, command, data=None, check=True, timeout=600):
        """COMMAND in the iPad's shell; DATA (bytes) on its standard input. The completed process,
        its output as bytes."""
        p = subprocess.run(self._ssh() + [command], input=data, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           env=self.env, timeout=timeout)
        if check and p.returncode != 0:
            raise SessionError("on the iPad, %r failed (%d): %s" % (command, p.returncode,
                                                                    p.stderr.decode(errors="replace").strip()))
        return p

    def stream(self, command, path, progress=None):
        """COMMAND in the iPad's shell with the file PATH on its standard input, sent in pieces;
        PROGRESS(sent, total) after each. The completed process."""
        total = os.path.getsize(path)
        p = subprocess.Popen(self._ssh() + [command], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, env=self.env)
        sent = 0
        try:
            with open(path, "rb") as f:
                for block in iter(lambda: f.read(1 << 20), b""):
                    p.stdin.write(block)
                    sent += len(block)
                    if progress:
                        progress(sent, total)
        except BrokenPipeError:
            pass
        out, err = p.communicate()          # closes stdin
        return subprocess.CompletedProcess(p.args, p.returncode, out, err)

    def text(self, command, **kw):
        return self.run(command, **kw).stdout.decode(errors="replace")

    def interactive(self, command):
        """COMMAND with the terminal attached (for passwd). Its exit status."""
        return subprocess.run(self._ssh()[:1] + ["-t"] + self._ssh()[2:] + [command], env=self.env).returncode

    def trust(self, public_key):
        """Expect the host key PUBLIC_KEY ("type base64 ...", read over this session) from the next
        connection on. SSH refuses a host whose key type is new next to a known one."""
        with open(self.known_hosts, "a") as f:
            f.write("ipad-%s %s\n" % (self.udid, " ".join(public_key.split()[:2])))
        self.close()

    def push(self, local, remote_dir):
        """LOCAL copied into REMOTE_DIR under a name made from its contents (iOS kills a signed
        program rewritten in place), checked; its path on the iPad."""
        data = open(local, "rb").read()
        digest = hashlib.sha256(data).hexdigest()
        remote = "%s/%s-%s" % (remote_dir, os.path.basename(local), digest[:12])
        self.run("mkdir -p %s && [ -f %s ] || { cat > %s.part && chmod 755 %s.part && mv %s.part %s; }" %
                 ((shlex.quote(remote_dir),) + (shlex.quote(remote),) * 5), data=data)
        got = self.text("openssl dgst -sha256 %s" % shlex.quote(remote)).strip().split()[-1]
        if got != digest:
            raise SessionError("%s arrived damaged on the iPad" % local)
        return remote

    def close(self):
        subprocess.run(self._ssh()[:1] + ["-O", "exit"] + self._ssh()[2:], env=self.env,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
