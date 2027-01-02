# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# What the msb-* programs do (design 4.3, 4.4, 7.3, 10.4 steps 8 and 10, 10.5): mail account, identity keys, the SSH
# limit, the website certificate and its expiry, the proxy's ranges, and uninstall. Each takes a steps.Run, so the
# tests give it a temporary folder and a runner that only records.
import functools
import hashlib
import importlib
import os
import re
import time
import shutil
import sys

from . import backup, common, firewall, leftovers, questions, render, ssh, steps, upgrade
from .common import Stop

ASIDE_SUFFIX = ".before-promotion"


def installed_run(runner=None, root="/", io=None, package=steps.PACKAGE, broker_setup=None, finished=True):
    """A steps.Run of the finished install on this machine; stops where there is none. finished=False: the install
    may still be running (its last step)."""
    manifest = common.Manifest(common.path(root, common.MANIFEST))
    if not manifest.has("state", "finished") and (finished or not manifest.entries):
        raise Stop("no finished installation of the gateway here")
    app = os.path.join(package, "app")
    if app not in sys.path:
        sys.path.insert(0, app)
    return steps.Run(answers=common.load_answers(root), runner=runner or common.Runner(), root=root, io=io,
                     package=package, broker_setup=broker_setup, manifest=manifest)


def database_login(ctx):
    """Where the local root login is refused, asks for the administrator login (not stored)."""
    probe = ["mariadb", "--batch", "--protocol=socket", "-e", "SELECT 1"]
    if ctx.runner.run(probe).ok:
        return
    while True:
        user = ctx.io.ask("MariaDB administrator (empty: stop):")
        if not user:
            raise Stop("no database login: nothing was changed")
        password = ctx.io.secret("Its password:")
        if ctx.runner.run(probe + ["--user=" + user], env={"MYSQL_PWD": password}).ok:
            ctx.answers.db_admin = (user, password)
            return
        ctx.io.say("that login was refused")


def update_env(ctx, changes, remove=()):
    """Changes lines of web.env and restarts the web app."""
    values = steps.read_env(ctx.root)
    for key in remove:
        values.pop(key, None)
    values.update(changes)
    steps.write_env(ctx, values)
    ctx.check("systemctl", "restart", "msb-web")


MAIL_KEYS = tuple("MAIL_" + k for k in ("HOST", "PORT", "SECURITY", "USER", "PASSWORD", "SENDER"))


def _alone(program):
    """Runs the program only while no upgrade and no other change runs (common.exclusive)."""
    @functools.wraps(program)
    def wrapped(ctx, *args, **kwargs):
        with common.exclusive(ctx.root):
            return program(ctx, *args, **kwargs)
    return wrapped


def mail_account(ctx):
    """The mail account of web.env as questions.send_test_mail takes it, or None."""
    values = steps.read_env(ctx.root)
    if not values.get("MAIL_HOST"):
        return None
    mail = {key[len("MAIL_"):].lower(): values.get(key, "") for key in MAIL_KEYS}
    mail["port"] = int(mail["port"] or 587)
    return mail


@_alone
def set_mail(ctx, off=False, send=questions.send_test_mail):
    """msb-mail [--off]: an account is kept only when its test mail arrived; else nothing changes."""
    if off:
        update_env(ctx, {}, MAIL_KEYS)
        ctx.say("The mail account is removed.")
        return True
    mail = questions.ask_mail_account(ctx.io, send)
    if mail is None:
        ctx.say("Nothing was changed.")
        return False
    update_env(ctx, steps.mail_values(mail), MAIL_KEYS)
    ctx.say("The mail account is stored.")
    return True


# ---- identity keys (design 7.3) ------------------------------------------------------------------------------------

def der_line(ctx, pem):
    """The base64 line of a PUBLIC KEY block."""
    return "".join(line.strip() for line in pem.strip().splitlines()[1:-1])


def check_new_spare(ctx, line, main_line):
    line = questions.clean(line)
    if not questions.check_spare(ctx.runner, line):
        raise Stop("that is not the line of a P-256 public key: nothing was changed")
    if line == main_line:
        raise Stop("that is the key the server uses now, which cannot be its own spare: nothing was changed")
    return line


def new_connection_line(ctx, spare):
    ctx.answers.spare_key = spare
    line = steps.connection_line(ctx.answers, steps.public_pem(ctx))
    conf = common.InstallConf.load(ctx.path(common.INSTALL_CONF))
    conf.values["spare_key"] = spare
    conf.save()
    update_env(ctx, {"CONNECTION_LINE": line})
    ctx.say("Connection line:")
    ctx.say("  " + line)
    return line


def say_spare_needs_adding(ctx):
    ctx.say("Dongles added before do not know this spare key. Add each of them again: open its settings, Cloud link, "
            "and paste the new line above.")


@_alone
def set_spare(ctx, line):
    """msb-newkey --spare: stores a new spare public key and rewrites the connection line."""
    line = check_new_spare(ctx, line, der_line(ctx, steps.public_pem(ctx)))
    line = new_connection_line(ctx, line)
    say_spare_needs_adding(ctx)
    return line


def restart_on_key(ctx):
    ctx.check("systemctl", "restart", "mosquitto")
    ctx.check("systemctl", "reload", "nginx")
    ctx.check("systemctl", "restart", "msb-web")


@_alone
def install_key(ctx, key_file, spare=None, unprovisioned=False):
    """msb-newkey --install: the given private key, which has to be the spare that dongles were given, becomes the
    dongle ports' key. unprovisioned (msb-newkey --replace): a key no dongle holds, after a yes; every dongle then has
    to be linked again on its own page. The old key and certificate are kept aside."""
    if not os.path.isfile(key_file):
        raise Stop("no such file: %s" % key_file)
    with open(key_file, encoding="ascii", errors="replace") as f:
        text = f.read()
    passphrase = ctx.io.secret("Passphrase of that key file:") if "ENCRYPTED" in text else ""
    # The passphrase goes on standard input, never on the command line.
    if passphrase:
        opened = ctx.runner.run(["openssl", "pkey", "-in", key_file, "-passin", "stdin"], input=passphrase + "\n")
    else:
        opened = ctx.runner.run(["openssl", "pkey", "-passin", "pass:"], input=text)
    if not opened.ok or "PRIVATE KEY" not in opened.out:
        raise Stop("that file holds no private key that can be read: nothing was changed")
    public = ctx.runner.run(["openssl", "pkey", "-pubout"], input=opened.out)
    if not public.ok or not questions.check_spare(ctx.runner, der_line(ctx, public.out)):
        raise Stop("only a P-256 private key will do: nothing was changed")
    promoted = der_line(ctx, public.out)
    if not unprovisioned and promoted != ctx.answers.spare_key:
        raise Stop("that is not the spare key the dongles were given%s: they would all stop connecting. Nothing was "
                   "changed. Where the spare is lost as well: sudo msb-newkey --replace <key file>"
                   % ("" if ctx.answers.spare_key else " (this server has no spare)"))
    if unprovisioned and promoted != ctx.answers.spare_key:
        ctx.say("No dongle holds this key. Every dongle stops connecting until it is linked again on its own "
                "settings page, which can only be done in its own network.")
        if not questions.yes(ctx.io, "Replace the server's key?"):
            raise Stop("nothing was changed")
    new_spare = bool(spare)
    if spare:
        spare = check_new_spare(ctx, spare, promoted)
    else:
        stored = ctx.answers.spare_key
        spare = "" if stored == promoted else stored

    for name in (common.DONGLE_KEY, common.DONGLE_CRT):
        shutil.copy2(ctx.path(name), ctx.path(name + ASIDE_SUFFIX))
    os.chmod(ctx.path(common.DONGLE_KEY + ASIDE_SUFFIX), 0o600)
    common.write_file(ctx.root, common.DONGLE_KEY, opened.out, 0o640)
    common.remove_file(ctx.root, common.DONGLE_CRT)
    try:
        ctx.check("openssl", "req", "-x509", "-new", "-key", ctx.path(common.DONGLE_KEY), "-days", "36500",
                  "-subj", "/", "-addext", "subjectAltName=critical,IP:127.0.0.1",
                  "-addext", "basicConstraints=critical,CA:TRUE",
                  "-addext", "keyUsage=critical,digitalSignature,keyCertSign", "-out", ctx.path(common.DONGLE_CRT))
        ctx.check("chown", "root:mosquitto", ctx.path(common.DONGLE_KEY))
        os.chmod(ctx.path(common.DONGLE_CRT), 0o644)
        ctx.check("nginx", "-t")
        # mosquitto reads key and certificate again; the web app trusts the new certificate after its restart.
        restart_on_key(ctx)
        if not steps.healthy(ctx):
            raise Stop("the web app does not reach the broker with the new key")
    except BaseException:
        for name, mode in ((common.DONGLE_KEY, 0o640), (common.DONGLE_CRT, 0o644)):
            shutil.copy2(ctx.path(name + ASIDE_SUFFIX), ctx.path(name))
            os.chmod(ctx.path(name), mode)
        ctx.runner.run(["chown", "root:mosquitto", ctx.path(common.DONGLE_KEY)])
        # Best effort, each on its own: what runs must be running on the old key again.
        for argv in (["systemctl", "restart", "mosquitto"], ["systemctl", "reload", "nginx"],
                     ["systemctl", "restart", "msb-web"]):
            ctx.runner.run(argv)
        ctx.say("The former key is back.")
        raise
    line = new_connection_line(ctx, spare)
    if not spare:
        ctx.say("No spare key is left. Make one (tools/make_cloud_key.py) and add it: sudo msb-newkey --spare '<line>'")
    if new_spare:
        say_spare_needs_adding(ctx)
    ctx.say("Delete the copy of the key file you moved to this server.")
    return line


# ---- SSH limit (design 10.4 step 10) --------------------------------------------------------------------------------

def _delete_words(rule):
    words = rule.raw.split(" comment ", 1)[0].split()
    return ["ufw", "delete"] + words[1:]


@_alone
def limit_ssh(ctx, from_value, sources):
    """msb-ssh-limit: allows the SSH ports from the given sources, then removes the allows from anywhere. Nothing
    changes unless the person's own connection is established now and inside the list."""
    ports = list(ctx.answers.ssh_ports)
    found = questions.peer(ctx.runner, from_value, ports)
    if not found:
        raise Stop("no established SSH connection has the address of --from as its other end: nothing was changed")
    if found[1] not in ports:
        ports.append(found[1])
    try:
        sources = questions.parse_sources(" ".join(sources))
    except ValueError as error:
        raise Stop("not usable: %s. Nothing was changed." % error)
    if not sources or not questions.covers(sources, found[0]):
        raise Stop("the list does not contain %s, the address you are connected from: nothing was changed" % found[0])
    for port in ports:
        for source in sources:
            ctx.check("ufw", "allow", "from", source, "to", "any", "port", str(port), "proto", "tcp")
    rules = firewall.status(ctx.runner)
    done = set()
    for port in ports:
        for rule in firewall.allows(rules, port):
            if not rule.anywhere or rule.raw in done:
                continue
            done.add(rule.raw)
            if not rule.ports:
                ctx.say("The rule '%s' opens every port and is left; remove it yourself to limit SSH." % rule.raw)
                continue
            # A rule that also opens other ports keeps them open, as before.
            for other in rule.ports:
                if other not in ports:
                    ctx.check("ufw", "allow", "%d/tcp" % other)
            ctx.check(*_delete_words(rule))
    kept = sorted({r.source for port in ports for r in firewall.allows(firewall.status(ctx.runner), port)
                   if not r.anywhere})
    ctx.say("SSH is now allowed from: %s" % ", ".join(kept or sources))


# ---- the website certificate (design 4.3) ---------------------------------------------------------------------------

@_alone
def replace_certificate(ctx):
    """msb-cert: a new certificate and key, taken the same way as at the install."""
    if ctx.answers.cert_way != 1:
        raise Stop("this installation uses Let's Encrypt, which renews by itself")
    cert, key = questions.ask_pair(ctx.io, ctx.runner, ctx.answers.web_name)
    old = [(name, common.read_text(ctx.root, name), mode)
           for name, mode in ((common.WEB_CRT, 0o644), (common.WEB_KEY, 0o600))]
    common.write_file(ctx.root, common.WEB_CRT, cert, 0o644)
    common.write_file(ctx.root, common.WEB_KEY, key, 0o600)
    test = ctx.runner.run(["nginx", "-t"])
    if test.ok:
        test = ctx.runner.run(["systemctl", "reload", "nginx"])
    if not test.ok:
        for name, text, mode in old:
            common.write_file(ctx.root, name, text, mode)
        raise Stop("nginx refuses the new pair; the old one is back:\n%s" % (test.err or test.out))
    ctx.say("The new certificate is in place.")
    check_certificate(ctx)


@_alone
def set_origin_ca(ctx, value):
    """msb-cert --origin-pull-ca <file> | none: whether only Cloudflare's client certificate gets the website."""
    a = ctx.answers
    if not a.proxied:
        raise Stop("this installation is not behind Cloudflare: authenticated origin pulls do not apply")
    text = "" if value == "none" else questions.read_ca(ctx.runner, value)
    if upgrade.edited_by_hand(ctx, common.NGINX_CONF):
        raise Stop("%s was changed by hand, so it is not written again: nothing was changed" % common.NGINX_CONF)
    if text and not questions.yes(ctx.io, "Cloudflare must already present this certificate (Authenticated Origin "
                                          "Pulls on for the website's name), else every visitor is refused. Does it?"):
        ctx.say("Nothing was changed.")
        return
    old_ca = common.read_text(ctx.root, common.PROXY_CA)
    old_conf = common.read_text(ctx.root, common.NGINX_CONF)
    if text:
        common.write_file(ctx.root, common.PROXY_CA, text, 0o644)
    a.proxy_ca = text
    steps.put(ctx, common.NGINX_CONF, render.nginx_conf(a), 0o644)
    test = ctx.runner.run(["nginx", "-t"])
    if test.ok:
        test = ctx.runner.run(["systemctl", "reload", "nginx"])
    if not test.ok:
        steps.put(ctx, common.NGINX_CONF, old_conf, 0o644)
        if old_ca is None:
            common.remove_file(ctx.root, common.PROXY_CA)
        else:
            common.write_file(ctx.root, common.PROXY_CA, old_ca, 0o644)
        raise Stop("nginx refuses that CA file; nothing was changed:\n%s" % (test.err or test.out))
    if not text:
        common.remove_file(ctx.root, common.PROXY_CA)
    ctx.say("Only Cloudflare's client certificate now gets the website." if text else
            "No client certificate is asked for any more.")


def notices_module():
    return importlib.import_module("msbweb.notices")


def admin_address(ctx):
    result = ctx.runner.run(["mariadb", "--batch", "--skip-column-names", "--protocol=socket", "msb", "-e",
                             "SELECT email FROM accounts WHERE is_admin = 1"])
    return result.out.strip().split("\n")[0] if result.ok else ""


def notice(ctx, ident, text, notices=None, send=questions.send_test_mail):
    """Raises (text) or clears (None) one notice: journal, notices.json and, where mail is set, one mail to the
    administrator when the notice is new."""
    notices = notices or notices_module()
    file_path = ctx.path(common.NOTICES)
    if text is None:
        notices.clear(file_path, ident)
    else:
        known = any(n["id"] == ident for n in notices.read(file_path))
        notices.raise_(file_path, ident, text)
        ctx.say(text)          # standard output of a service goes to the journal
        mail = mail_account(ctx)
        address = admin_address(ctx) if mail and not known else ""
        if address:
            try:
                send(mail, address, text)
            except Exception as error:      # the notice stands; the mail is only a second way
                ctx.say("The mail about it could not be sent: %s" % error)


def send_notice_mail(mail, address, text):
    """One notice by mail, through msbweb's own mailer."""
    import asyncio
    config = importlib.import_module("msbweb.config")
    mailer = importlib.import_module("msbweb.mail")
    asyncio.run(mailer.Mailer(config.load(common.WEB_ENV).mail).send(address, "Mini Split Buddy gateway notice",
                                                                    text + "\n"))


def check_certificate(ctx, notices=None, send=send_notice_mail):
    """msb-certcheck: a notice when fewer than 30 days are left, cleared once a longer one is in place."""
    result = ctx.runner.run(["openssl", "x509", "-noout", "-checkend", str(30 * 86400), "-in",
                             ctx.path(common.WEB_CRT)])
    if result.ok:
        notice(ctx, "certificate", None, notices, send)
        return True
    notice(ctx, "certificate", "The website's certificate has fewer than 30 days left: make a new one and run "
                               "'sudo msb-cert'.", notices, send)
    return False


# ---- the proxy's ranges (design 4.4) --------------------------------------------------------------------------------

@_alone
def check_ranges(ctx, apply=False, notices=None, send=send_notice_mail):
    """msb-ranges [--apply]. Without --apply nothing changes but the notice."""
    if not ctx.answers.proxied:
        raise Stop("this installation is not behind a proxy")
    saved = ctx.answers.proxy_ranges
    fresh = questions.fetch_ranges(ctx.runner)
    added = [r for r in fresh if r not in saved]
    gone = [r for r in saved if r not in fresh]
    if not added and not gone:
        notice(ctx, "proxy-ranges", None, notices, send)
        ctx.say("The published ranges have not changed.")
        return True
    text = "The proxy's published address ranges changed (%d new, %d gone). Run 'sudo msb-ranges --apply'." \
        % (len(added), len(gone))
    if not apply:
        notice(ctx, "proxy-ranges", text, notices, send)
        return False

    rules = firewall.status(ctx.runner)
    both = any(80 in r.ports for r in firewall.allows(rules, 443))
    ports = (80, 443) if both else (443,)
    additions = [firewall._range_allow(r, ports) for r in added
                 if not any(x.source == r for x in firewall.allows(rules, 443))]
    mine = {}
    for kind in ("rule", "adopted"):
        for argv in ctx.manifest.values(kind):
            if "from" in argv:
                mine[(argv[argv.index("from") + 1], argv[argv.index("port") + 1])] = (kind, argv)
    deletions = []
    for rule in rules:
        key = (rule.source, ",".join(map(str, rule.ports)))
        if (rule.simple and rule.source in gone and rule.ports and set(rule.ports) <= {80, 443}
                and key in mine):
            deletions.append((firewall.Command(("ufw", "allow", "from", rule.source, "to", "any", "port", key[1],
                                                "proto", "tcp")), mine[key]))
    ctx.say("New ranges: %s" % (", ".join(added) or "none"))
    ctx.say("Ranges no longer published: %s" % (", ".join(gone) or "none"))
    for command in additions:
        ctx.say("  " + " ".join(command.argv))
    for command, _ in deletions:
        ctx.say("  " + " ".join(command.delete()))
    if not questions.yes(ctx.io, "Apply these changes?"):
        ctx.say("Nothing was changed.")
        return False
    steps.apply_rules(ctx, additions)
    ctx.answers.proxy_ranges = fresh
    common.write_file(ctx.root, common.PROXY_RANGES, "".join(r + "\n" for r in fresh), 0o644)
    steps.put(ctx, common.PROXY_GEO, render.proxy_geo(fresh), 0o644)
    ctx.check("nginx", "-t")
    ctx.check("systemctl", "reload", "nginx")
    for command, (kind, argv) in deletions:
        ctx.check(*command.delete())
        ctx.manifest.forget(kind, argv)
    notice(ctx, "proxy-ranges", None, notices, send)
    return True


# ---- dongles, sign-up and the second factor --------------------------------------------------------------------------

_MAC = re.compile(r"(?:[0-9a-fA-F]{2}[:-]){5}[0-9a-fA-F]{2}|[0-9a-fA-F]{12}")


def dongle_login(text):
    """The login name of a dongle: the name itself (32 hex characters), or the one that firmware before 2.5.0-rc7 makes
    of its MAC address. A dongle linked by a later line has a random name, which --account lists."""
    text = text.strip()
    if re.fullmatch(r"[0-9a-fA-F]{32}", text):
        return text.lower()
    if not _MAC.fullmatch(text):
        raise Stop("give the dongle's MAC address (six pairs of hex digits) or its 32 character name")
    mac = bytes.fromhex(re.sub(r"[:-]", "", text))
    return hashlib.sha256(b"msb-dongle-v1" + mac).hexdigest()[:32]   # as the dongle makes it (src/cloud_id.cpp)


def release(ctx, what):
    """msb-release: takes a dongle off the account that holds it. False where nothing was changed."""
    login = dongle_login(what)
    row = steps.mariadb(ctx, "SELECT a.id, a.username FROM devices d JOIN accounts a ON a.id = d.account_id "
                             "WHERE d.id = UNHEX('%s');\n" % login, "msb").strip()
    if not row:
        ctx.say("No account holds that dongle: nothing was changed.")
        return False
    account_id, user = row.split("\t")
    if not questions.yes(ctx.io, "Release the dongle from the account %s?" % user):
        ctx.say("Nothing was changed.")
        return False
    # The web app is stopped, so no running step races the change. At its start it removes the broker login and the row.
    with common.exclusive(ctx.root):
        _release(ctx, login, account_id, user)
    ctx.say("Released. Its owner to be can now add it with a new line.")
    return True


def _release(ctx, login, account_id, user):
    ctx.check("systemctl", "stop", "msb-web")
    try:
        steps.mariadb(ctx, "UPDATE devices SET state = 'removing' WHERE id = UNHEX('%s');\n"
                           "INSERT INTO audit (time, admin_id, admin_user, action, target_id, target_user, dongles, "
                           "address) VALUES (UNIX_TIMESTAMP(), 0, 'console', 'release', %d, %s, 1, 'console');\n"
                      % (login, int(account_id), steps.sql_text(user)), "msb")
    finally:
        ctx.check("systemctl", "start", "msb-web")


def release_account(ctx, user):
    """msb-release --account: lists the dongles of an account and releases the chosen one. A random login name cannot
    be worked out from the dongle. False where nothing was changed."""
    out = steps.mariadb(ctx, "SELECT LOWER(HEX(d.id)), d.name, COALESCE(d.last_seen, 0) FROM devices d "
                             "JOIN accounts a ON a.id = d.account_id WHERE a.username = %s "
                             "ORDER BY d.created, d.id;\n" % steps.sql_text(user), "msb")
    rows = [line.split("\t") for line in out.split("\n") if line]
    if not rows:
        ctx.say("No such account, or it holds no dongle: nothing was changed.")
        return False
    for number, (login, name, seen) in enumerate(rows, 1):
        when = time.strftime("%Y-%m-%d %H:%M UTC", time.gmtime(int(seen))) if int(seen) else "never"
        shown = "".join(c if c.isprintable() else "?" for c in name) or "(no name)"
        ctx.say("  %d. %s   last seen %s   %s" % (number, shown, when, login))
    chosen = ctx.io.ask("Which number do you want to release (Enter for none)?").strip()
    if not chosen.isdecimal() or not 1 <= int(chosen) <= len(rows):
        ctx.say("Nothing was changed.")
        return False
    return release(ctx, rows[int(chosen) - 1][0])


def signup_switch(ctx, what):
    """msb-signup on|off|status."""
    if what != "status":
        with common.exclusive(ctx.root):
            steps.mariadb(ctx, "INSERT INTO settings (name, value) VALUES ('signup', '%s') "
                               "ON DUPLICATE KEY UPDATE value = VALUES(value);\n" % ("on" if what == "on" else "off"),
                          "msb")
    state = steps.mariadb(ctx, "SELECT value FROM settings WHERE name = 'signup';\n", "msb").strip()
    ctx.say("Sign-up is %s." % ("open" if state == "on" else "closed"))
    return state == "on"


def totp_off(ctx):
    """msb-totp off: the administrator's second factor, its recovery codes, sessions and app tokens go, and the
    count of wrong codes with them."""
    admins = "(SELECT id FROM accounts WHERE is_admin = 1)"
    with common.exclusive(ctx.root):
        steps.mariadb(ctx, "UPDATE accounts SET totp_secret = NULL, totp_last_step = NULL WHERE is_admin = 1;\n"
                       "DELETE FROM recovery_codes WHERE account_id IN %s;\n"
                       "DELETE FROM sessions WHERE account_id IN %s;\n"
                       "DELETE FROM app_tokens WHERE account_id IN %s;\n"
                       "DELETE FROM push_subscriptions WHERE account_id IN %s;\n"
                           "DELETE FROM settings WHERE name LIKE 'totp\\_wrong\\_%%';\n" % (admins, admins, admins, admins),
                      "msb")
    ctx.say("The second factor is off and the administrator is signed out, apps included. Sign in with the password, "
            "then turn it on again on the account page.")


# ---- uninstall (design 10.5) -----------------------------------------------------------------------------------------

@_alone
def uninstall(ctx):
    """Removes what the manifest lists, of a finished install or an unfinished one. Packages stay, and so do the firewall rules that were there before, the allows
    of the SSH ports (removing one could lock the person out) and an SSH source limit."""
    io = ctx.io
    if not questions.yes(io, "Uninstall the gateway from this server?"):
        raise Stop("nothing was changed")
    manifest = ctx.manifest
    finished = manifest.has("state", "finished")

    def there(*names):
        """A finished install is always asked; an unfinished one only about what exists."""
        return finished or any(os.path.exists(ctx.path(name)) for name in names)

    if manifest.has("database", "msb") or manifest.has("dbuser", "msb@localhost"):
        database_login(ctx)
    if finished and questions.yes(io, "Write a last backup first?"):
        ctx.say("Backup: %s" % backup.make(ctx.runner, ctx.root))
    drop_keys = there(common.DONGLE_KEY) and questions.yes(
        io, "Delete the dongle key? Without it, or a backup, dongles cannot find this server again.")
    drop_certs = (manifest.has("certbot", ctx.answers.web_name) or there(common.WEB_CRT)) and questions.yes(io, "Delete the website certificates?")
    drop_backups = there(common.BACKUP_DIR) and questions.yes(io, "Delete the backups?")

    for name in [os.path.basename(n) for n in manifest.values("file") if n.startswith(common.UNIT_DIR + "/msb-")]:
        if name.endswith((".timer", ".service")):
            ctx.runner.run(["systemctl", "disable", "--now", name])
    ctx.runner.run(["systemctl", "disable", "--now", "mosquitto"])

    kept_conf = manifest.has("kept", common.NGINX_CONF)
    if kept_conf:
        shutil.copy2(ctx.path(common.NGINX_CONF + ".dist"), ctx.path(common.NGINX_CONF))
    # The earlier web server's files go back before nginx starts on its earlier configuration, and before the backup
    # folder, which holds their only copy, can be deleted.
    restored, partly = leftovers.restore(ctx)
    for name in restored:
        ctx.say("Put back: %s" % name)
    if kept_conf or restored:
        result = ctx.runner.run(["nginx", "-t"])
        if result.ok:
            result = ctx.runner.run(["systemctl", "restart", "nginx"])
            if not result.ok:
                ctx.say("nginx did not restart: %s" % (result.err or result.out))
        else:
            ctx.say("The earlier web server configuration does not pass 'nginx -t', so nginx was not restarted. "
                    "Repair it, then run: sudo systemctl restart nginx\n%s" % (result.err or result.out))

    if manifest.has("database", "msb"):
        steps.mariadb(ctx, "DROP DATABASE IF EXISTS msb;\n")
    if manifest.has("dbuser", "msb@localhost"):
        steps.mariadb(ctx, "DROP USER IF EXISTS 'msb'@'localhost';\n")

    for name, family in ((common.BEFORE_RULES, 4), (common.BEFORE6_RULES, 6)):
        text = common.read_text(ctx.root, name)
        if text is None:
            continue
        new = firewall.remove_block(text) if manifest.has("block", name) else text
        if manifest.has("ping", name):
            new = firewall.restore_ping(new)
        if new != text:
            common.write_file(ctx.root, name, new, 0o640)
    for command in firewall.recorded_rules(manifest):
        words = command.argv
        ports = words[words.index("port") + 1] if "port" in words else words[-1].split("/")[0]
        if not {int(p) for p in ports.split(",")} & set(ctx.answers.ssh_ports):
            ctx.runner.run(command.delete())
    ctx.runner.run(["ufw", "reload"])

    if manifest.has("certbot", ctx.answers.web_name) and drop_certs:
        ctx.runner.run(["certbot", "delete", "--non-interactive", "--cert-name", ctx.answers.web_name])
    for where in manifest.values("link"):
        common.remove_file(ctx.root, where)
    keep = common.BACKUP_DIR + "/kept"
    held = []
    if not drop_keys:
        held += [common.DONGLE_KEY, common.DONGLE_CRT]
    if not drop_certs:
        held += [common.WEB_CRT, common.WEB_KEY, common.PROXY_CA]
    held = [name for name in held if os.path.exists(ctx.path(name))]
    # An archive with something that is not back as it was outlives the backups.
    archives = {}
    if drop_backups:
        for name in partly:
            with open(ctx.path(name), "rb") as f:
                archives[os.path.basename(name)] = f.read()
        shutil.rmtree(ctx.path(common.BACKUP_DIR), ignore_errors=True)
    if held or archives:
        common.make_dir(ctx.root, keep, 0o700)
        os.chmod(ctx.path(common.BACKUP_DIR), 0o700)
        for name in held:
            shutil.copyfile(ctx.path(name), ctx.path(keep + "/" + os.path.basename(name)))
            os.chmod(ctx.path(keep + "/" + os.path.basename(name)), 0o600)
        for name, content in archives.items():
            common.write_file(ctx.root, keep + "/" + name, content, 0o600)

    for name in manifest.values("file"):
        # A file that replaced one of a package is put back, not removed.
        if name in (common.NGINX_CONF, common.MOSQUITTO_CONF, common.MOSQUITTO_APPARMOR_LOCAL) and manifest.has("kept", name):
            continue
        common.remove_file(ctx.root, name)
    if manifest.has("kept", common.MOSQUITTO_CONF):
        shutil.copy2(ctx.path(common.MOSQUITTO_CONF + ".dist"), ctx.path(common.MOSQUITTO_CONF))
    if manifest.has("kept", common.MOSQUITTO_APPARMOR_LOCAL):
        shutil.copy2(ctx.path(common.MOSQUITTO_APPARMOR_LOCAL + ".dist"), ctx.path(common.MOSQUITTO_APPARMOR_LOCAL))
    if manifest.has("file", common.MOSQUITTO_APPARMOR_LOCAL) and os.path.exists(ctx.path(common.MOSQUITTO_APPARMOR)):
        # The broker's profile is loaded again without the gateway's lines.
        ctx.runner.run(["apparmor_parser", "-r", common.MOSQUITTO_APPARMOR])
    common.remove_file(ctx.root, common.DRAFT)
    for name in (common.MOSQUITTO_MSB, common.STATE_DIR, common.OPT_DIR):
        shutil.rmtree(ctx.path(name), ignore_errors=True)
    if manifest.has("user", "msbweb"):
        ctx.runner.run(["userdel", "msbweb"])
    if manifest.has("sshd", ssh.DROPIN):
        ctx.say("SSH still takes keys only. To allow passwords again: sudo rm %s && sudo systemctl reload ssh"
                % ssh.DROPIN)
    shutil.rmtree(ctx.path(common.CONF_DIR))
    ctx.check("systemctl", "daemon-reload")
    if held or archives:
        ctx.say("Kept, readable by root only: %s" % ctx.path(keep))
    ctx.say("The gateway is removed. Installed packages stay.")
    if manifest.has("package", "mosquitto"):
        ctx.say("Before installing again on this server: sudo apt-get purge mosquitto && sudo rm -r /etc/mosquitto")

