# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Files an earlier web server set-up left in nginx's folders: the installer's nginx.conf reads none of them. They are
# put into an archive beside the backups and removed. An unused private key of such a set-up is removed without a copy.
import os
import re
import tarfile
import tempfile
import time

from . import common, upgrade
from .common import Stop

FOLDERS = ("/etc/nginx/sites-enabled", "/etc/nginx/sites-available", "/etc/nginx/conf.d")
OLD_KEY = "/etc/ssl/msb/control-origin.key"
_HEADER = re.compile(r"^# configuration file (.+):$", re.M)


def resolve(ctx, name):
    """The machine path a chain of links ends at."""
    for _ in range(20):
        real = ctx.path(name)
        if not os.path.islink(real):
            return name
        target = os.readlink(real)
        if ctx.root != "/" and target.startswith(ctx.root.rstrip("/") + "/"):
            target = target[len(ctx.root.rstrip("/")):]
        name = os.path.normpath(os.path.join(os.path.dirname(name), target))
    return name


def candidates(ctx, dump):
    """The entries of nginx's folders that neither nginx reads nor the installer made."""
    read = set(_HEADER.findall(dump))
    read |= {resolve(ctx, name) for name in read}
    found = []
    for folder in FOLDERS:
        if not os.path.isdir(ctx.path(folder)):
            continue
        for entry in sorted(os.listdir(ctx.path(folder))):
            name = folder + "/" + entry
            real = ctx.path(name)
            if os.path.isdir(real) and not os.path.islink(real):
                continue
            if name in read or resolve(ctx, name) in read or ctx.manifest.has("file", name):
                continue
            found.append(name)
    return found


def clean(ctx, now=None):
    """Removes what nginx no longer reads. Nothing is removed where what it reads cannot be told."""
    result = ctx.runner.run(["nginx", "-T"])
    if not result.ok:
        ctx.say("Old web server files are left: nginx's configuration could not be read.")
        return []
    dump = result.out
    if not ctx.manifest.has("file", common.NGINX_CONF) or upgrade.edited_by_hand(ctx, common.NGINX_CONF):
        ctx.say("Old web server files are left: %s is not the installer's own." % common.NGINX_CONF)
        return []
    removed = candidates(ctx, dump)
    if removed:
        common.make_dir(ctx.root, common.BACKUP_DIR, 0o700)
        stamp = time.strftime("%Y%m%d-%H%M%S", time.gmtime(now))
        # A name of its own (0600): an install and an upgrade can clean within the same second.
        fd, made = tempfile.mkstemp(prefix="nginx-leftovers-%s-" % stamp, suffix=".tar.gz",
                                    dir=ctx.path(common.BACKUP_DIR))
        archive = "%s/%s" % (common.BACKUP_DIR, os.path.basename(made))
        # Listed before anything is removed: uninstall puts back what these archives hold.
        ctx.manifest.record("leftovers", archive)
        with os.fdopen(fd, "wb") as raw, tarfile.open(fileobj=raw, mode="w:gz") as out:
            for name in removed:
                out.add(ctx.path(name), arcname=name.lstrip("/"))
        ctx.say("Old web server files that nginx does not read are kept in %s and removed:" % archive)
        for name in removed:
            os.unlink(ctx.path(name))
            ctx.say("  %s" % name)
    if os.path.lexists(ctx.path(OLD_KEY)) and OLD_KEY not in dump:
        os.unlink(ctx.path(OLD_KEY))
        ctx.say("Removed, not used by nginx: %s" % OLD_KEY)
        removed.append(OLD_KEY)
    if removed:
        test = ctx.runner.run(["nginx", "-t"])
        if not test.ok:
            raise Stop("nginx -t fails after the clean-up: %s" % (test.err or test.out))
    return removed


def restore(ctx):
    """Puts the files of the listed archives back (uninstall), the newest archive first and never over something that
    is there. Returns (the names put back, the archives that hold something which is not back as it was).

    Not tarfile's "data" filter: it refuses the absolute links of sites-enabled. Only files and links directly in
    nginx's three folders are taken."""
    back, partly = [], []
    for archive in sorted(ctx.manifest.values("leftovers"), reverse=True):
        if not os.path.exists(ctx.path(archive)):
            continue
        whole = True
        try:
            with tarfile.open(ctx.path(archive), "r:gz") as source:
                for member in source.getmembers():
                    name = "/" + member.name
                    if os.path.normpath(name) != name or os.path.dirname(name) not in FOLDERS \
                            or not (member.isfile() or member.issym()):
                        whole = False
                        continue
                    real = ctx.path(name)
                    data = source.extractfile(member).read() if member.isfile() else None
                    if os.path.lexists(real):
                        whole = whole and _same(real, member, data)
                        continue
                    os.makedirs(os.path.dirname(real), exist_ok=True)
                    if member.issym():
                        os.symlink(member.linkname, real)
                    else:
                        fd = os.open(real, os.O_WRONLY | os.O_CREAT | os.O_EXCL, member.mode & 0o777)
                        with os.fdopen(fd, "wb") as out:
                            out.write(data)
                        os.chmod(real, member.mode & 0o777)
                    back.append(name)
        except (OSError, tarfile.TarError) as error:
            ctx.say("%s could not be unpacked: %s" % (archive, error))
            whole = False
        if not whole:
            partly.append(archive)
    return back, partly


def _same(real, member, data):
    """Whether what is there is what the archive holds."""
    if member.issym():
        return os.path.islink(real) and os.readlink(real) == member.linkname
    if os.path.islink(real) or not os.path.isfile(real):
        return False
    with open(real, "rb") as f:
        return f.read() == data
