# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# SSH without passwords. The drop-in is written only where the person's own key is proven to work: a public key file
# that sshd reads holds it, and the journal shows a sign-in with it. Every failure leaves SSH as it was.
import os
import re

from . import common, questions
from .common import Stop

DROPIN = "/etc/ssh/sshd_config.d/00-msb.conf"
TEXT = """# Written by the Mini Split Buddy installer: sign in with a key only.
# To allow passwords again: sudo rm /etc/ssh/sshd_config.d/00-msb.conf && sudo systemctl reload ssh
PasswordAuthentication no
KbdInteractiveAuthentication no
X11Forwarding no
"""
MUST_BE_NO = ("passwordauthentication", "kbdinteractiveauthentication", "x11forwarding")
# Only one user from one address is asked of sshd.
OTHERS = "A Match block in sshd's configuration can still allow passwords for other users or networks."
RECENT = "-30 days"   # how old the sign-in that proves the key may be where no present connection is named
_ACCEPTED = re.compile(r"Accepted publickey for (\S+) from (\S+) port (\d+) ssh2: \S+ (SHA256:[A-Za-z0-9+/]+)")


def login_user():
    """The person behind sudo, else root."""
    return os.environ.get("SUDO_USER") or "root"


def effective(ctx, user, address):
    """What sshd does for this user from this address: {option: value} of "sshd -T"."""
    out = ctx.check("sshd", "-T", "-C", "user=%s,host=localhost,addr=%s" % (user, address)).out
    found = {}
    for line in out.splitlines():
        key, _, value = line.partition(" ")
        found.setdefault(key.lower(), value.strip())
    return found


def sign_ins(ctx, user, address=None, port=None):
    """[(address, fingerprint)] of the user's accepted key sign-ins in the journal, the newest first. With address and
    port only those of that one connection; else those of the last 30 days."""
    argv = ["journalctl", "-u", "ssh", "--no-pager", "-o", "cat"]
    if address is None:
        argv += ["--since", RECENT]
    found = []
    for line in reversed(ctx.check(*argv).out.splitlines()):
        match = _ACCEPTED.search(line)
        if not match or match.group(1) != user:
            continue
        if address is not None and (questions.plain_address(match.group(2)) != address or match.group(3) != port):
            continue
        entry = (match.group(2), match.group(4))
        if entry not in found:
            found.append(entry)
    return found


def _account(ctx, user):
    """(user number, home folder) of the user."""
    fields = ctx.check("getent", "passwd", user).out.strip().split(":")
    if len(fields) < 7 or not fields[2].isdigit():
        raise Stop("the account %s could not be read" % user)
    return int(fields[2]), fields[5]


def _safe(path, owner):
    """Owned by the user or root and writable by neither group nor others, as sshd's StrictModes asks."""
    held = os.stat(path)
    return held.st_uid in (0, owner) and not held.st_mode & 0o022


def key_fingerprints(ctx, user, settings):
    """The fingerprints of the public keys in the files sshd reads for this user. Stop where there is none that can be
    relied on."""
    owner, home = _account(ctx, user)
    found = set()
    for name in settings.get("authorizedkeysfile", "").split():
        if name == "none":
            continue
        name = name.replace("%%", "\0").replace("%h", home).replace("%u", user).replace("\0", "%")
        if not name.startswith("/"):
            name = home + "/" + name
        real = ctx.path(name)
        if not os.path.isfile(real) or not os.path.getsize(real):
            continue
        if not all(_safe(item, owner) for item in (real, os.path.dirname(real), ctx.path(home))):
            raise Stop("%s, its folder or %s can be written by others, so sshd may not use it" % (name, home))
        listed = ctx.runner.run(["ssh-keygen", "-l", "-f", real])
        if listed.ok:
            found.update(word for line in listed.out.splitlines() for word in line.split()[1:2])
    if not found:
        raise Stop("%s has no authorized SSH key: add one (ssh-copy-id) and sign in with it" % user)
    return found


def proven_address(ctx, user, from_value):
    """The address a sign-in with a present key came from. from_value is the person's SSH_CONNECTION, or empty."""
    address = port = None
    if from_value:
        here = questions.peer(ctx.runner, from_value, list(ctx.answers.ssh_ports))
        words = from_value.split()
        if not here or len(words) < 2:
            raise Stop("no established SSH connection has the address of --from as its other end")
        address, port = here[0], words[1]
    for source, fingerprint in sign_ins(ctx, user, address, port):
        settings = effective(ctx, user, source)
        if settings.get("pubkeyauthentication") != "yes":
            raise Stop("sshd does not accept keys for %s" % user)
        methods = settings.get("authenticationmethods", "any").split()
        if not any(one == "any" or all(part.startswith("publickey") for part in one.split(",")) for one in methods):
            raise Stop("sshd asks %s for more than a key, so turning passwords off would lock them out" % user)
        if fingerprint in key_fingerprints(ctx, user, settings):
            return source
    raise Stop("the journal shows no sign-in of %s with a key that is in the key file%s: sign in with your key and "
               "run this again" % (user, " from this connection" if from_value else " in the last 30 days"))


def _reload(ctx):
    ctx.check("systemctl", "try-reload-or-restart", "ssh")


def _apply(ctx, user, from_value):
    previous = common.read_text(ctx.root, DROPIN)
    # Uninstall leaves the drop-in; a later install finds it as this program writes it and takes it over.
    if previous is not None and previous != TEXT and not ctx.manifest.has("sshd", DROPIN):
        raise Stop("%s exists and was not written by the installer" % DROPIN)
    if previous == TEXT and all(effective(ctx, user, "127.0.0.1").get(k) == "no" for k in MUST_BE_NO):
        ctx.manifest.record("sshd", DROPIN)
        ctx.say("SSH already takes keys only. %s" % OTHERS)
        return
    address = proven_address(ctx, user, from_value)

    def back():
        if previous is None:
            common.remove_file(ctx.root, DROPIN)
        else:
            common.write_file(ctx.root, DROPIN, previous, 0o644)

    ctx.manifest.record("sshd", DROPIN)
    common.write_file(ctx.root, DROPIN, TEXT, 0o644)
    try:
        ctx.check("sshd", "-t")
        settings = effective(ctx, user, address)
        still = [key for key in MUST_BE_NO if settings.get(key) != "no"]
        if still:
            raise Stop("another line of sshd's configuration is read first and keeps %s" % ", ".join(still))
    except (Stop, OSError):
        back()
        raise
    try:
        _reload(ctx)
    except Stop:
        back()
        ctx.runner.run(["systemctl", "try-reload-or-restart", "ssh"])
        raise
    ctx.say("SSH now takes keys only: password sign-in is off. This is a server-wide setting, not one for %s alone, whose "
            "key was the one checked: other users who signed in with a password now need a key. %s" % (user, OTHERS))
    ctx.say("Open a second SSH session before you close this one. To undo: sudo rm %s && sudo systemctl reload ssh"
            % DROPIN)


def harden(ctx, user, from_value=""):
    """Turns password sign-in off. True when it is off; else says why, leaves SSH as it was and returns False."""
    try:
        _apply(ctx, user, from_value)
        return True
    except (Stop, OSError) as error:
        ctx.say("SSH was left as it was: %s." % error)
        ctx.say('To try again: sudo msb-ssh-harden --from "$SSH_CONNECTION"')
        return False
