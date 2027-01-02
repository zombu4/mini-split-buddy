# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Backup and restore (design 10.5). A backup is one archive of the database dump, the broker's plugin file, the dongle
# key and certificate, /etc/msb-cloud/ and the server version that made it. It holds passwords and private keys, so it
# is root's alone (0700 folder, 0600 files), and old ones go after 30 days.
import io
import os
import shutil
import tarfile
import tempfile
import time

from . import common, steps, upgrade
from .common import Stop

KEEP_DAYS = 30
PREFIX = "msb-backup-"
# What every backup holds; web.crt, web.key and proxy-ca.pem are there where the install has them.
REQUIRED = ("VERSION", "database.sql", "dynamic-security.json", "dongle.key", "dongle.crt", "etc/web.env",
            "etc/install.conf", "etc/manifest")


def installed_version(root):
    link = common.path(root, common.CURRENT)
    # The link names the machine's path: followed here, so that it stays under `root`.
    folder = os.readlink(link) if os.path.islink(link) else common.CURRENT
    text = common.read_text(root, folder + "/VERSION")
    if text is None:
        raise Stop("%s/VERSION is missing" % common.CURRENT)
    return text.strip()


def dump_database(runner, root, target):
    """The data through the web app's own account, which may read it and nothing else."""
    password = steps.read_env(root).get("DB_PASSWORD")
    if not password:
        raise Stop("web.env holds no database password")
    runner.check(["mariadb-dump", "--user=msb", "--protocol=socket", "--single-transaction", "--skip-triggers",
                  "--hex-blob", "--result-file=" + target, "msb"], env={"MYSQL_PWD": password})


def prune(root, now=None):
    """Backups older than 30 days go."""
    folder = common.path(root, common.BACKUP_DIR)
    limit = (now or time.time()) - KEEP_DAYS * 86400
    removed = []
    for name in os.listdir(folder) if os.path.isdir(folder) else []:
        full = os.path.join(folder, name)
        if name.startswith(PREFIX) and name.endswith(".tar.gz") and os.path.getmtime(full) < limit:
            os.unlink(full)
            removed.append(name)
    return removed


def make(runner, root="/", now=None):
    """Writes one backup into /var/backups/msb-cloud and returns its path (the real path)."""
    folder = common.path(root, common.BACKUP_DIR)
    os.makedirs(folder, exist_ok=True)
    os.chmod(folder, 0o700)
    stamp = time.strftime("%Y%m%d-%H%M%S", time.gmtime(now))
    target = os.path.join(folder, "%s%s.tar.gz" % (PREFIX, stamp))
    number = 1
    while os.path.exists(target):
        number += 1
        target = os.path.join(folder, "%s%s-%d.tar.gz" % (PREFIX, stamp, number))
    work = tempfile.mkdtemp(prefix=".making-", dir=folder)
    try:
        dump_database(runner, root, os.path.join(work, "database.sql"))
        shutil.copyfile(common.path(root, common.DYNSEC), os.path.join(work, "dynamic-security.json"))
        shutil.copyfile(common.path(root, common.DONGLE_KEY), os.path.join(work, "dongle.key"))
        shutil.copyfile(common.path(root, common.DONGLE_CRT), os.path.join(work, "dongle.crt"))
        os.mkdir(os.path.join(work, "etc"))
        conf = common.path(root, common.CONF_DIR)
        for name in os.listdir(conf):
            full = os.path.join(conf, name)
            if os.path.isfile(full):
                shutil.copyfile(full, os.path.join(work, "etc", name))
        with open(os.path.join(work, "VERSION"), "w", encoding="ascii") as f:
            f.write(installed_version(root) + "\n")
        fd = os.open(target, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, "wb") as raw, tarfile.open(fileobj=raw, mode="w:gz") as out:
            for name in sorted(os.listdir(work)):
                out.add(os.path.join(work, name), arcname=name)
    finally:
        shutil.rmtree(work)
    prune(root, now)
    return target


def unpack(archive, folder, own_version):
    """Unpacks a backup into `folder` (a new root-only one) after its parts and version are checked. Returns the version
    that made it. A backup of a newer server than this code is refused."""
    try:
        with tarfile.open(archive, "r:gz") as source:
            names = source.getnames()
            missing = [n for n in REQUIRED if n not in names]
            if missing:
                raise Stop("this is not a backup of the gateway: it holds no %s" % ", ".join(missing))
            source.extractall(folder, filter="data")
    except (OSError, tarfile.TarError) as error:
        raise Stop("the backup cannot be read: %s" % error)
    with open(os.path.join(folder, "VERSION"), encoding="ascii") as f:
        version = f.read().strip()
    if upgrade.version_key(version) > upgrade.version_key(own_version):
        raise Stop("the backup was made by server %s, which is newer than this one (%s): install that release or a "
                   "later one" % (version, own_version))
    return version


def stored_answers(folder):
    """The answers of the backup's install.conf, with the mail account of its web.env (restore asks neither again)."""
    answers = common.InstallConf.load(os.path.join(folder, "etc", "install.conf")).answers()
    ranges = os.path.join(folder, "etc", "proxy-ranges")
    if os.path.exists(ranges):
        with open(ranges, encoding="ascii") as f:
            answers.proxy_ranges = f.read().split()
    for name, field in (("web.crt", "cert_pem"), ("web.key", "key_pem"), ("proxy-ca.pem", "proxy_ca")):
        full = os.path.join(folder, "etc", name)
        if os.path.exists(full):
            with open(full, encoding="ascii") as f:
                setattr(answers, field, f.read())
    answers.admin_hash = ""
    return answers


def load_database(ctx, dump):
    """Replaces the database with the dump, then applies the schema steps above its version."""
    steps.mariadb(ctx, "DROP DATABASE IF EXISTS msb; CREATE DATABASE msb CHARACTER SET utf8mb4;\n")
    with io.open(dump, encoding="utf-8", errors="surrogateescape") as f:
        steps.mariadb(ctx, f.read(), "msb")
    steps.apply_schema(ctx)


def load_dump(ctx, archive):
    """Puts a backup's database back as it was, without any schema step: the rollback of a failed upgrade."""
    with tempfile.TemporaryDirectory() as folder:
        with tarfile.open(archive, "r:gz") as source:
            source.extract("database.sql", folder, filter="data")
        steps.mariadb(ctx, "DROP DATABASE IF EXISTS msb; CREATE DATABASE msb CHARACTER SET utf8mb4;\n")
        with io.open(os.path.join(folder, "database.sql"), encoding="utf-8", errors="surrogateescape") as f:
            steps.mariadb(ctx, f.read(), "msb")


def restore_here(ctx, folder):
    """Puts an unpacked backup back on this installed server (msb-restore): database, broker file, dongle key and
    certificate, website certificate, web.env and the stored answers. The update key, the code and the manifest stay
    this machine's own."""
    with common.exclusive(ctx.root):
        _restore(ctx, folder)


def _restore(ctx, folder):
    ctx.check("systemctl", "stop", "msb-web")
    ctx.check("systemctl", "stop", "mosquitto")
    for name, target, mode, owner in (
            ("dynamic-security.json", common.DYNSEC, 0o600, "mosquitto:mosquitto"),
            ("dongle.key", common.DONGLE_KEY, 0o640, "root:mosquitto"),
            ("dongle.crt", common.DONGLE_CRT, 0o644, "root:root"),
            ("etc/web.env", common.WEB_ENV, 0o640, "root:msbweb"),
            ("etc/web.crt", common.WEB_CRT, 0o644, "root:root"),
            ("etc/web.key", common.WEB_KEY, 0o600, "root:root"),
            ("etc/proxy-ca.pem", common.PROXY_CA, 0o644, "root:root")):
        source = os.path.join(folder, name)
        if os.path.exists(source):
            with open(source, "rb") as f:
                common.write_file(ctx.root, target, f.read(), mode)
            ctx.check("chown", owner, ctx.path(target))
    # A backup of an earlier version holds no client id for the web app's login; the broker is still stopped.
    ctx.broker().bind_web_client(ctx.path(common.DYNSEC), ctx.broker().APP_CLIENT_ID)
    answers = stored_answers(folder)
    ranges = common.read_text(ctx.root, common.PROXY_RANGES, "")
    answers.proxy_ranges = ranges.split()        # the ranges in force here stay
    if not answers.proxy_ca and answers.proxied:
        # A backup from before origin pulls were turned on does not turn them off.
        answers.proxy_ca = common.read_text(ctx.root, common.PROXY_CA, "")
        if answers.proxy_ca:
            ctx.say("The backup holds no origin pull CA: the one in force here stays.")
    elif not answers.proxied and os.path.exists(ctx.path(common.PROXY_CA)):
        common.remove_file(ctx.root, common.PROXY_CA)
        ctx.say("The restored website is not behind Cloudflare: authenticated origin pulls are now off.")
    common.InstallConf.from_answers(ctx.path(common.INSTALL_CONF), answers).save()
    ctx.answers = answers
    password = steps.read_env(ctx.root)["DB_PASSWORD"]
    steps.create_database(ctx, password)
    load_database(ctx, os.path.join(folder, "database.sql"))
    steps.forget_waiting(ctx)
    steps.ensure_push_key(ctx)
    upgrade.write_configs(ctx)
    ctx.check("systemctl", "daemon-reload")
    ctx.check("systemctl", "start", "mosquitto")
    ctx.check("systemctl", "restart", "nginx")
    ctx.check("systemctl", "start", "msb-web")
    if not steps.healthy(ctx):
        raise Stop("the web app does not answer after the restore: see 'journalctl -u msb-web'")
