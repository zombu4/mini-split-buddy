# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Signed server updates (design 10.6) and the upgrade itself (design 10.5). Nothing is unpacked before its signature
# verifies against the update key the installation holds, and the version inside has to be higher than the installed
# one. There is no switch to skip the check.
#
# msb-upgrade (the installed version) downloads, verifies and unpacks, then hands over to the new version's
# setup/upgrade, so changed configuration is written by the version that brings it.
import json
import os
import re
import shutil
import tarfile
import tempfile

from . import common, firewall, render, steps
from .common import Stop

RELEASES = "https://api.github.com/repos/zombu4/mini-split-buddy/releases"
DOWNLOAD = "https://github.com/zombu4/mini-split-buddy/releases/download/server-v%s/%s"
TAG = "server-v"


def version_key(text):
    """A sortable key of "X.Y.Z" or "X.Y.Z-rcN"; an -rcN ranks below the same version without it. ValueError else."""
    part = r"(0|[1-9][0-9]*)"
    found = re.fullmatch(r"%s\.%s\.%s(?:-rc([1-9][0-9]*))?" % (part, part, part), text)
    if not found:
        raise ValueError("not a server version: %r" % text)
    rc = found.group(4)
    return tuple(int(found.group(i)) for i in (1, 2, 3)) + ((1, 0) if rc is None else (0, int(rc)))


def asset_names(version):
    archive = "msb-server-%s.tar.gz" % version
    return archive, archive + ".sig"


def pick_release(pages):
    """The highest version among the releases of `pages` (lists as the GitHub API gives them) whose tag is server-v...,
    that are no draft, carry both server assets and have no -rcN. None when there is none."""
    best = None
    for page in pages:
        for release in page:
            tag = release.get("tag_name") or ""
            if not tag.startswith(TAG) or release.get("draft"):
                continue
            version = tag[len(TAG):]
            try:
                key = version_key(version)
            except ValueError:
                continue
            names = {asset.get("name") for asset in release.get("assets") or []}
            if key[3] == 0 or not set(asset_names(version)) <= names:
                continue
            if best is None or key > best[0]:
                best = (key, version)
    return best[1] if best else None


def release_pages(runner):
    """Every page of the release list, following the Link header's rel="next". A page that cannot be read stops."""
    url = RELEASES + "?per_page=100"
    while url:
        result = runner.run(["curl", "-fsS", "--max-time", "30", "-D", "-", "-H", "User-Agent: msb-upgrade",
                             "-H", "Accept: application/vnd.github+json", url])
        head, _, body = result.out.replace("\r\n", "\n").partition("\n\n")
        try:
            page = json.loads(body) if result.ok else None
        except ValueError:
            page = None
        if not isinstance(page, list):
            raise Stop("the list of releases could not be read (%s)" % url)
        yield page
        url = None
        for line in head.split("\n"):
            if line.lower().startswith("link:"):
                found = re.search(r'<(https://api\.github\.com/[^>]+)>;\s*rel="next"', line)
                url = found.group(1) if found else None


def download(runner, version, folder):
    """Both assets of a release into `folder`."""
    paths = []
    for name in asset_names(version):
        target = os.path.join(folder, name)
        result = runner.run(["curl", "-fsSL", "--proto", "=https", "--proto-redir", "=https", "--max-time", "600",
                             "-o", target, DOWNLOAD % (version, name)])
        if not result.ok:
            raise Stop("%s could not be downloaded" % name)
        paths.append(target)
    return paths


def verify(archive, sig, pubkey, runner=None):
    """Checks the signature of `archive` against the public key file and returns the VERSION it holds. Nothing of the
    archive is unpacked before the signature has verified."""
    runner = runner or common.Runner()
    if not os.path.exists(pubkey):
        raise Stop("this installation holds no update key (%s): an update cannot be checked, so none is taken" % pubkey)
    if not os.path.exists(sig):
        raise Stop("there is no signature file %s" % sig)
    result = runner.run(["openssl", "dgst", "-sha256", "-verify", pubkey, "-signature", sig, archive])
    if not result.ok:
        raise Stop("the signature of %s does not verify: nothing was changed" % os.path.basename(archive))
    try:
        with tarfile.open(archive, "r:gz") as source:
            version = source.extractfile("VERSION").read().decode("ascii").strip()
        version_key(version)
    except (OSError, KeyError, AttributeError, ValueError, tarfile.TarError):
        raise Stop("the archive holds no usable VERSION")
    return version


def check_newer(version, installed):
    if version_key(version) <= version_key(installed):
        raise Stop("version %s is not higher than the installed %s: nothing was changed" % (version, installed))


def unpack(archive, version, root="/"):
    """Unpacks a verified archive into /opt/msb-cloud/<version> and returns that folder."""
    target = common.path(root, common.OPT_DIR + "/" + version)
    current = common.path(root, common.CURRENT)
    if os.path.realpath(current) == os.path.realpath(target):
        raise Stop("%s is the version in use: nothing was changed" % target)
    os.makedirs(os.path.dirname(target), exist_ok=True)
    # What an earlier, cut run left under the version's name is moved to a name of its own, outside this run's
    # folder, and only removed once the complete new folder stands in its place.
    aside = os.path.join(os.path.dirname(target), ".aside-" + version)
    finish_publication(target, aside)
    work = tempfile.mkdtemp(prefix=".unpack-", dir=os.path.dirname(target))
    try:
        temp = os.path.join(work, "new")
        with tarfile.open(archive, "r:gz") as source:
            source.extractall(temp, filter="data")
        os.chmod(temp, 0o755)
        if os.path.lexists(target):
            # A process that dies between the two renames must leave no operator link without its program.
            links_to_current(root, version)
            os.rename(target, aside)
        os.rename(temp, target)
    finally:
        shutil.rmtree(work, ignore_errors=True)
        finish_publication(target, aside)
    return target


def finish_publication(target, aside):
    """Ends a publication, this run's or an interrupted one: the earlier copy goes back where nothing took its place,
    and is removed where the new one stands."""
    if not os.path.lexists(aside):
        return
    if os.path.lexists(target):
        shutil.rmtree(aside, ignore_errors=True)
        return
    try:
        os.rename(aside, target)
    except OSError as error:
        raise Stop("%s could not be put back (%s): the complete earlier copy is kept at %s" % (target, error, aside))


def links_to_current(root, version):
    """Points each msb-* link of /usr/local/sbin that names a program of `version`'s folder at the one in use."""
    folder = common.path(root, common.SBIN)
    for name in os.listdir(folder) if os.path.isdir(folder) else ():
        link = os.path.join(folder, name)
        if (name.startswith("msb-") and os.path.islink(link)
                and os.readlink(link).startswith(common.OPT_DIR + "/" + version + "/")):
            temp = link + ".new"
            if os.path.lexists(temp):
                os.unlink(temp)
            os.symlink(common.CURRENT + "/setup/" + name, temp)
            os.replace(temp, link)


# ---- what the person was asked --------------------------------------------------------------------------------------

class Told:
    """The answers of an upgrade, kept with its version outside what a rollback puts back: a rerun of the same version
    asks nothing that was answered before."""

    def __init__(self, root, version):
        self.root, self.version = root, version
        try:
            held = json.loads(common.read_text(root, common.UPGRADE_ANSWERS, "{}"))
        except ValueError:
            held = {}
        self.held = held if held.get("version") == version else {"version": version}

    def answer(self, kind, key, ask):
        """The stored answer, or ask() and keep it."""
        answers = self.held.setdefault(kind, {})
        if key not in answers:
            answers[key] = ask()
            common.write_file(self.root, common.UPGRADE_ANSWERS, json.dumps(self.held) + "\n", 0o600)
        return answers[key]

    def forget(self):
        common.remove_file(self.root, common.UPGRADE_ANSWERS)


# ---- the files a version owns --------------------------------------------------------------------------------------

def desired_files(ctx):
    """[(machine path, text, mode)] of every configuration file this version writes for these answers."""
    a = ctx.answers
    files = [(common.NGINX_CONF, render.nginx_conf(a), 0o644),
             (common.WEB_UNIT, render.web_unit(), 0o644),
             (common.ERROR_FILE, render.error_body(a), 0o644),
             (common.PROXY_GEO, render.proxy_geo(a.proxy_ranges if a.proxied else []), 0o644)]
    files += [(common.UNIT_DIR + "/" + name, text, 0o644) for name, text in render.timer_units(a).items()]
    files += steps.broker_files(ctx)
    files += steps.apt_files(ctx)
    if a.cert_way == 2:
        files.append((common.RENEW_HOOK, render.renewal_hook(), 0o755))
    return files


def edited_by_hand(ctx, name):
    """True when a listed file no longer holds what the installer last wrote."""
    sums = [value[1] for value in ctx.manifest.values("sum") if value[0] == name]
    text = common.read_text(ctx.root, name)
    return bool(sums) and text is not None and steps.digest(text) != sums[-1]


def write_configs(ctx, confirm=None):
    """Writes the configuration files. A file edited by hand is replaced only on a yes of `confirm(name)`, with a copy
    kept; without `confirm` it is left. A new path that something else holds stops the run."""
    wanted = desired_files(ctx)
    for name, text, _ in wanted:
        current = common.read_text(ctx.root, name)
        if not ctx.manifest.has("file", name) and current is not None and current != text:
            raise Stop("%s exists and was not made by the installer" % name)
    for name, text, mode in wanted:
        current = common.read_text(ctx.root, name)
        if current != text and edited_by_hand(ctx, name):
            if not (confirm and confirm(name)):
                ctx.say("%s was changed by hand; it is left as it is." % name)
                continue
            shutil.copy2(ctx.path(name), ctx.path(name + ".msb-edited"))
            ctx.say("%s was changed by hand; the copy is %s.msb-edited" % (name, name))
        steps.put(ctx, name, text, mode)


def new_openings(ctx):
    """Firewall allows this version wants and the machine does not have."""
    return firewall.plan_rules(firewall.status(ctx.runner), ctx.answers, ctx.manifest, "public")


def snapshot(ctx):
    """{machine path: bytes or None} of every file the upgrade may rewrite."""
    names = set(ctx.manifest.values("file")) | {common.BEFORE_RULES, common.BEFORE6_RULES, common.MANIFEST}
    names -= {common.DYNSEC, common.DONGLE_KEY}       # never rewritten by an upgrade
    saved = {}
    for name in sorted(names):
        try:
            with open(ctx.path(name), "rb") as f:
                saved[name] = (f.read(), os.stat(ctx.path(name)).st_mode & 0o7777)
        except FileNotFoundError:
            saved[name] = None
    return saved


def put_back(ctx, saved, now_listed):
    for name in now_listed:
        if name not in saved:
            common.remove_file(ctx.root, name)      # added by the upgrade
    for name, held in saved.items():
        if held is None:
            common.remove_file(ctx.root, name)
        else:
            common.write_file(ctx.root, name, held[0], held[1])
    if os.path.exists(ctx.path(common.WEB_ENV)):
        ctx.check("chown", "root:msbweb", ctx.path(common.WEB_ENV))


def restart_services(ctx):
    ctx.check("systemctl", "daemon-reload")
    ctx.check("systemctl", "restart", "mosquitto")
    ctx.check("nginx", "-t")
    ctx.check("systemctl", "restart", "nginx")
    ctx.check("systemctl", "restart", "msb-web")


def program_links(ctx, folder):
    """Points each msb-* link of /usr/local/sbin, which people and timers start, at that program in `folder`. Only
    where this version has the program."""
    for where in ctx.manifest.values("link"):
        name = os.path.basename(where)
        real = ctx.path(where)
        if not os.path.islink(real) or not os.path.isfile(os.path.join(ctx.package, "setup", name)):
            continue
        temp = real + ".new"
        if os.path.lexists(temp):
            os.unlink(temp)
        os.symlink(folder + "/" + name, temp)
        os.replace(temp, real)


def running_programs(ctx):
    """The msb-* programs that run now. One started before its link was moved may be an earlier version's, which does
    not take the upgrade's lock."""
    pattern = re.compile(r"(?:%s|%s/[^/]+/setup)/(msb-[a-z-]+)" % (re.escape(common.SBIN), re.escape(common.OPT_DIR)))
    proc, found = ctx.path("/proc"), set()
    for pid in os.listdir(proc) if os.path.isdir(proc) else ():
        if not pid.isdigit() or int(pid) == os.getpid():
            continue
        try:
            with open(os.path.join(proc, pid, "cmdline"), "rb") as f:
                argv = f.read().decode("utf-8", "replace").split("\0")
        except OSError:
            continue        # it has ended
        if "python" in os.path.basename(argv[0]):
            found.update(m.group(1) for m in map(pattern.fullmatch, argv[1:]) if m)
    return sorted(found)


def apply(ctx, version, old_version, confirm_file, confirm_rule, make_backup, restore_database, done=lambda: None):
    """The whole upgrade under one hold of the lock, what follows the commit included. done() runs last of all."""
    with common.exclusive(ctx.root, inherited=True):
        _apply(ctx, version, old_version, confirm_file, confirm_rule, make_backup, restore_database)
        after_upgrade(ctx)
        done()


def _apply(ctx, version, old_version, confirm_file, confirm_rule, make_backup, restore_database):
    """The upgrade to the code in ctx.package (/opt/msb-cloud/<version>), from `old_version`. confirm_file(name) and
    confirm_rule(text) ask the person (default no). make_backup() writes a backup and returns its path;
    restore_database(path) loads that backup's database again after a failure.

    Order: what only adds to the machine (packages) first, with the old version serving; then the msb-* links are moved
    to this version, whose programs take the upgrade's lock, and nothing is changed while an earlier one still runs;
    then the web app is stopped
    and the backup taken, so that it holds everything ever accepted; the database is put back only where a step that
    changes it had begun; the new version serves nobody until it has been checked."""
    a = ctx.answers
    new_packages = [p for p in steps.PACKAGES if not steps.installed(ctx.runner, p)]
    if new_packages:
        ctx.say("New packages: %s" % ", ".join(new_packages))
        # The package lists may be old: a package added by this version has to be found.
        ctx.check("apt-get", "update", env=steps.APT_ENV)
        steps.install_packages(ctx, new_packages)
    installed_links = common.CURRENT + "/setup"
    # Before anything the rollback would put back is read: every program started from here on takes the lock.
    try:
        program_links(ctx, common.OPT_DIR + "/" + version + "/setup")
        running = running_programs(ctx)
        if running:
            raise Stop("%s still runs: nothing was changed; let it finish (or close it) and upgrade again"
                       % ", ".join(running))
        ctx.check("systemctl", "stop", "msb-web")
    except BaseException:
        program_links(ctx, installed_links)
        raise
    # Until the database is touched, whatever goes wrong leaves the old version to be started again.
    try:
        archive = make_backup()
        ctx.say("Backup: %s" % archive)
        saved = snapshot(ctx)
        links_before = list(ctx.manifest.values("link"))
        files_before = list(ctx.manifest.values("file"))
    except BaseException:
        program_links(ctx, installed_links)
        ctx.runner.run(["systemctl", "start", "msb-web"])
        raise
    added_rules = []
    bound, previous_binding = False, None
    database_changed = False
    try:
        common.write_file(ctx.root, common.MAINTENANCE, "upgrade to %s\n" % version, 0o644)
        database_changed = True
        steps.apply_schema(ctx)
        steps.ensure_push_key(ctx)
        steps.point_current(ctx, version)
        write_configs(ctx, confirm_file)
        # A file edited by hand is left as it is, and may include others: what mosquitto reads as a whole counts.
        faults = steps.broker_faults(ctx)
        if faults:
            raise Stop("%s: correct it, or let the upgrade replace mosquitto.conf"
                       % "; ".join("%s holds '%s'" % fault for fault in faults))
        changed = steps.write_rules_files(ctx)
        steps.load_firewall(ctx, changed)
        for command in new_openings(ctx):
            text = " ".join(command.argv)
            if confirm_rule(text):
                ctx.manifest.record("rule", list(command.argv))
                ctx.check(*command.argv)
                added_rules.append(command)
        steps.link_programs(ctx)
        source = os.path.join(ctx.package, "update_key.pem")
        if os.path.exists(source):
            # A new update key arrives only inside an archive the old one verified.
            with open(source, encoding="ascii") as f:
                steps.put(ctx, common.UPDATE_KEY, f.read(), 0o644)
        # The broker is stopped while its login file is edited: a running one could write its own list over it.
        ctx.check("systemctl", "stop", "mosquitto")
        broker = ctx.broker()
        previous_binding = broker.bind_web_client(ctx.path(common.DYNSEC), broker.APP_CLIENT_ID)
        bound = True
        # With the web app still stopped: a retained flag is taken, replayed and cleared by the broker as it runs now.
        ctx.check("systemctl", "restart", "mosquitto")
        steps.check_broker(ctx, steps.read_env(ctx.root)["BROKER_PASSWORD"])
        restart_services(ctx)
        if not steps.healthy(ctx):
            raise Stop("the new version does not answer")
        for name, text, _ in desired_files(ctx):
            if name.endswith(".timer"):
                ctx.check("systemctl", "enable", "--now", os.path.basename(name))
        common.remove_file(ctx.root, common.MAINTENANCE)
    except BaseException as error:
        ctx.say("The upgrade failed: %s" % error)
        ctx.say("Bringing %s back." % old_version)
        # Only what the upgrade listed: the dongle key and the broker's login file are listed from the install, are
        # never rewritten and so are not in `saved`; a rollback must not take them for new files and delete them.
        now_listed = [name for name in ctx.manifest.values("file") if name not in files_before]
        for command in added_rules:
            ctx.runner.run(command.delete())
        for where in ctx.manifest.values("link"):
            if where not in links_before:
                common.remove_file(ctx.root, where)
        ctx.runner.run(["systemctl", "stop", "msb-web"])
        if bound:
            # The old web app sends another client id. A file that cannot be edited must not stop the rest.
            try:
                ctx.runner.run(["systemctl", "stop", "mosquitto"])
                ctx.broker().bind_web_client(ctx.path(common.DYNSEC), previous_binding)
            except Exception as failure:
                ctx.say("The broker's login file could not be put back: %s" % failure)
        if database_changed:
            restore_database(archive)
        put_back(ctx, saved, now_listed)
        ctx.manifest = common.Manifest(ctx.path(common.MANIFEST))
        steps.point_current(ctx, old_version)
        # Only now, with the old database back: until then the programs that keep to the lock are the ones to be had.
        program_links(ctx, installed_links)
        ctx.runner.run(["ufw", "reload"])
        common.remove_file(ctx.root, common.MAINTENANCE)
        restart_services(ctx)
        if os.path.realpath(ctx.package) == os.path.realpath(ctx.path(common.OPT_DIR + "/" + version)):
            shutil.rmtree(ctx.package, ignore_errors=True)
        raise Stop("the upgrade to %s failed; %s runs again" % (version, old_version))
    ctx.say("Upgraded from %s to %s." % (old_version, version))


def after_upgrade(ctx):
    """What runs once the new version stands. Nothing here undoes the upgrade: each part reports and goes on."""
    from . import leftovers, ssh

    def signup():
        answer = steps.mariadb(ctx, "SELECT value FROM settings WHERE name = 'signup';\n", "msb").strip()
        if answer != "on":
            ctx.say("Sign-up is closed: nobody can make a new account until you open it (the account page, or "
                    "'sudo msb-signup on').")

    for name, part in (("the sign-up state", signup), ("old web server files", lambda: leftovers.clean(ctx)),
                       ("SSH", lambda: ssh.harden(ctx, ssh.login_user()))):
        try:
            part()
        except Exception as error:
            ctx.say("Not done, %s: %s" % (name, error))
