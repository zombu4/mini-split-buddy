# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# What the installer does (design 10.4), steps 1 to 10, in that order. Each step is safe to repeat, and from the
# manifest of step 1 on each thing is written into it before it is made, so a cut run is resumed (design 10.5).
# Nothing here asks a question that chooses anything: every answer was given before the first change.
import dataclasses
import hashlib
import importlib
import json
import os
import re
import secrets
import shutil
import sys
import time

from . import common, firewall, render
from .common import InstallConf, Manifest, Stop

PACKAGE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.realpath(__file__))))
FIRST_PACKAGES = ("ufw", "python3-argon2")
PACKAGES = ("nginx", "libnginx-mod-stream", "libnginx-mod-http-headers-more-filter", "mariadb-server", "mosquitto",
            "mosquitto-clients", "python3-aiohttp", "python3-aiomysql", "python3-paho-mqtt", "python3-argon2", "curl",
            "openssl", "python3-cryptography", "tzdata")
SERVICES = ("mosquitto", "msb-web", "nginx")
APT_ENV = {"DEBIAN_FRONTEND": "noninteractive"}
# The password goes to this program on standard input, never on a command line.
HASH_CODE = ("import sys; sys.path.insert(0, sys.argv[1]); from msbweb.security import hash_password; "
             "sys.stdout.write(hash_password(sys.stdin.read()))")
PUSH_KEY_CODE = ("import sys; sys.path.insert(0, sys.argv[1]); from msbweb.webpush import new_private_key; "
                 "sys.stdout.write(new_private_key())")


@dataclasses.dataclass
class Run:
    """What the steps share."""
    answers: common.Answers
    runner: common.Runner
    root: str = "/"
    restore: str = None          # the folder an archive of msb-backup was unpacked into
    package: str = PACKAGE       # the unpacked release: setup/, app/, web/, schema/
    io: object = None
    broker_setup: object = None  # msbsetup.mosquitto
    manifest: Manifest = None
    say_log: list = dataclasses.field(default_factory=list)

    def say(self, text):
        self.say_log.append(text)
        if self.io:
            self.io.say(text)

    def good(self, text):
        """Something that worked (green on a terminal)."""
        self.say_log.append(text)
        if self.io:
            self.io.good(text)

    def warn(self, text):
        """A problem to look at (yellow on a terminal)."""
        self.say_log.append(text)
        if self.io:
            self.io.warn(text)

    def path(self, name):
        return common.path(self.root, name)

    def check(self, *argv, **kw):
        return self.runner.check(list(argv), **kw)

    def broker(self):
        if self.broker_setup is None:
            self.broker_setup = importlib.import_module("msbsetup.mosquitto")
        return self.broker_setup


# ---- small things ------------------------------------------------------------------------------------------------

def installed(runner, package):
    result = runner.run(["dpkg-query", "-W", "-f", "${db:Status-Abbrev}", package])
    return result.ok and result.out.startswith("ii")


def install_packages(ctx, names):
    """apt-get install of those that are missing; installed ones are used as they are."""
    missing = [name for name in names if not installed(ctx.runner, name)]
    if not missing:
        return []
    if ctx.manifest:
        for name in missing:
            ctx.manifest.record("package", name)
    ctx.check("apt-get", "install", "-y", "--no-install-recommends", "--no-upgrade", *missing, env=APT_ENV)
    return missing


def digest(data):
    return hashlib.sha256(data if isinstance(data, bytes) else data.encode("utf-8", "surrogateescape")).hexdigest()


def put(ctx, name, content, mode):
    """Writes one configuration file of the installer: listed first, its sum kept so that an upgrade sees an edit by
    hand. True when the file changed."""
    ctx.manifest.record("file", name)
    ctx.manifest.record("sum", [name, digest(content)])
    return common.write_file(ctx.root, name, content, mode)


def keep_original(ctx, name):
    """Keeps the file that was there before the installer's own as <name>.dist, once."""
    if ctx.manifest.has("kept", name) or not os.path.exists(ctx.path(name)):
        return
    if ctx.manifest.has("file", name):
        return                   # already the installer's own
    ctx.manifest.record("kept", name)
    shutil.copy2(ctx.path(name), ctx.path(name + ".dist"))


def read_env(root, name=common.WEB_ENV):
    """KEY=value lines of web.env as a dict."""
    values = {}
    for line in (common.read_text(root, name, "")).splitlines():
        key, equals, value = line.partition("=")
        if equals and not key.startswith("#"):
            values[key] = value
    return values


def write_env(ctx, values, name=common.WEB_ENV):
    """web.env: root:msbweb 0640, one KEY=value a line, as msbweb.config.load reads it."""
    for key, value in values.items():
        if "\n" in str(value) or "\r" in str(value):
            raise Stop("%s holds a line break" % key)
    text = "".join("%s=%s\n" % (key, value) for key, value in values.items())
    common.write_file(ctx.root, name, text, 0o640)
    ctx.check("chown", "root:msbweb", ctx.path(name))


def mail_values(mail):
    """The web.env lines of a mail account; none without one."""
    if not mail:
        return {}
    return {"MAIL_" + key.upper(): mail[key] for key in ("host", "port", "security", "user", "password", "sender")}


# ---- database ------------------------------------------------------------------------------------------------------

def sql_text(value):
    """A string as an SQL literal."""
    return "'%s'" % str(value).replace("\\", "\\\\").replace("'", "''")


def mariadb(ctx, sql, database=None):
    """Runs SQL as the database administrator: the root login of the unix socket, or the one of question 11."""
    argv = ["mariadb", "--batch", "--skip-column-names", "--protocol=socket"]
    env = None
    if ctx.answers.db_admin:
        argv.append("--user=" + ctx.answers.db_admin[0])
        env = {"MYSQL_PWD": ctx.answers.db_admin[1]}
    if database:
        argv.append(database)
    return ctx.runner.check(argv, input=sql, env=env).out


def create_database(ctx, password):
    ctx.manifest.record("database", "msb")
    ctx.manifest.record("dbuser", "msb@localhost")
    mariadb(ctx, "CREATE DATABASE IF NOT EXISTS msb CHARACTER SET utf8mb4;\n"
                 "CREATE USER IF NOT EXISTS 'msb'@'localhost' IDENTIFIED BY %(pw)s;\n"
                 "ALTER USER 'msb'@'localhost' IDENTIFIED BY %(pw)s;\n"
                 "GRANT SELECT, INSERT, UPDATE, DELETE ON msb.* TO 'msb'@'localhost';\n"
            % {"pw": sql_text(password)})


def schema_files(package):
    """[(number, path)] of server/schema, in order."""
    folder = os.path.join(package, "schema")
    found = []
    for name in os.listdir(folder):
        stem, dot, end = name.partition(".")
        if end == "sql" and stem.isdigit():
            found.append((int(stem), os.path.join(folder, name)))
    return sorted(found)


def schema_version(ctx):
    """The newest schema step applied; 0 on an empty database and where none is recorded. A history with a step
    missing below the newest stops."""
    if not mariadb(ctx, "SHOW TABLES LIKE 'schema_version';\n", "msb").strip():
        return 0
    answer = mariadb(ctx, "SELECT COALESCE(MAX(version), 0), COUNT(*) FROM schema_version;\n", "msb").split()
    newest, count = (int(answer[0]), int(answer[1])) if answer else (0, 0)
    if newest != count:
        raise Stop("the database's schema history is not complete (%d entries, newest %d): nothing was changed; the "
                   "database is as it was (see 'A database the installer cannot read' in server/README.md)"
                   % (count, newest))
    return newest


# Every table of the schema files.
SCHEMA_TABLES = frozenset((
    "accounts", "devices", "sessions", "app_tokens", "mail_tokens", "audit", "refused_signins", "schema_version",
    "settings", "signup_log", "recovery_codes", "dongle_settings", "automations", "automation_pending",
    "user_notices", "push_subscriptions", "notice_outbox", "pause_notices"))


def holds_data(ctx):
    """Whether the database holds anything but what the schema files themselves put there: a table of another name, or
    any row besides the schema history and the closed sign-up."""
    for table in mariadb(ctx, "SHOW TABLES;\n", "msb").splitlines():
        if table not in SCHEMA_TABLES:
            return True
        if table == "schema_version":
            continue
        where = " WHERE NOT (name = 'signup' AND value = 'off')" if table == "settings" else ""
        if mariadb(ctx, "SELECT EXISTS (SELECT 1 FROM %s%s);\n" % (table, where), "msb").strip() not in ("", "0"):
            return True
    return False


def apply_schema(ctx):
    """Applies the steps above the database's schema_version."""
    applied = schema_version(ctx)
    if applied == 0:
        finished = ctx.manifest.has("state", "finished")
        tables = mariadb(ctx, "SHOW TABLES;\n", "msb").strip()
        # Only a first installation that the installer itself left unfinished, with nobody's data in it, is made anew:
        # a run cut inside the first schema file. Never a restored database: what was loaded is all there is of it.
        if finished or (tables and (ctx.restore or not ctx.manifest.has("database", "msb") or holds_data(ctx))):
            raise Stop("the database records no schema step but %s: nothing was changed; the database is as it was "
                       "(see 'A database the installer cannot read' in server/README.md)"
                       % ("this installation is finished" if finished else "holds data"))
        if tables:
            mariadb(ctx, "DROP DATABASE msb; CREATE DATABASE msb CHARACTER SET utf8mb4;\n")
    for number, file_path in schema_files(ctx.package):
        if number <= applied:
            continue
        with open(file_path, encoding="utf-8") as f:
            mariadb(ctx, f.read(), "msb")     # each schema file records itself in schema_version


def ensure_push_key(ctx):
    """The server's Web Push (VAPID) key, made once by the web app's own code and kept in the database, where only the
    web app's account and root read it. It goes to the database on standard input, never on a command line."""
    held = mariadb(ctx, "SELECT COUNT(*) FROM settings WHERE name = 'vapid_key';\n", "msb").strip()
    if held not in ("", "0"):
        return
    made = ctx.runner.check(["python3", "-I", "-c", PUSH_KEY_CODE, os.path.join(ctx.package, "app")]).out.strip()
    if not re.fullmatch(r"[A-Za-z0-9_-]{43}", made):
        raise Stop("the key for push notices could not be made")
    mariadb(ctx, "INSERT IGNORE INTO settings (name, value) VALUES ('vapid_key', %s);\n" % sql_text(made), "msb")


def forget_waiting(ctx):
    """After an old database was loaded: its waiting settings are not sent, and next times count from now."""
    mariadb(ctx, "DELETE FROM automation_pending;\nUPDATE automations SET next_due = NULL, armed = NULL, "
                 "recompute_from = NULL, filter_event = NULL;\nUPDATE dongle_settings SET filter_event = NULL;\n"
                 "DELETE FROM notice_outbox;\nDELETE FROM pause_notices;\n", "msb")


def add_administrator(ctx, username, address, password_hash):
    """The one administrator, if there is none."""
    if mariadb(ctx, "SELECT COUNT(*) FROM accounts WHERE is_admin = 1;\n", "msb").strip() not in ("", "0"):
        return
    mariadb(ctx, "INSERT INTO accounts (username, email, email_confirmed, password_hash, is_admin, created) VALUES "
                 "(%s, %s, 0, %s, 1, UNIX_TIMESTAMP());\n"
            % (sql_text(username), sql_text(address), sql_text(password_hash)), "msb")


def hash_password(runner, package, password):
    """The argon2id hash of the administrator's password, made by the web app's own code."""
    made = runner.check(["python3", "-I", "-c", HASH_CODE, os.path.join(package, "app")], input=password).out.strip()
    if not made.startswith("$argon2id$"):
        raise Stop("the administrator's password could not be hashed")
    return made


def store_answers(root, a):
    """An unfinished install whose answers were reviewed: install.conf, and the files step 1 wrote from the answers
    where those changed. A certificate that was not asked again is not in `a`, so its files are left alone."""
    InstallConf.from_answers(common.path(root, common.INSTALL_CONF), a).save()
    if a.proxied:
        common.write_file(root, common.PROXY_RANGES, "".join(r + "\n" for r in a.proxy_ranges), 0o644)
    else:
        common.remove_file(root, common.PROXY_RANGES)
    if a.cert_way == 2:
        common.remove_file(root, common.WEB_CRT)
        common.remove_file(root, common.WEB_KEY)
    elif a.cert_pem and a.key_pem:
        common.write_file(root, common.WEB_CRT, a.cert_pem, 0o644)
        common.write_file(root, common.WEB_KEY, a.key_pem, 0o600)


# ---- step 1 --------------------------------------------------------------------------------------------------------

def step1_record(ctx):
    """The first packages, the administrator's hash, and /etc/msb-cloud with the answers and the given files."""
    a = ctx.answers
    ctx.check("apt-get", "update", env=APT_ENV)
    missing = [p for p in FIRST_PACKAGES if not installed(ctx.runner, p)]
    if missing:
        ctx.check("apt-get", "install", "-y", "--no-install-recommends", "--no-upgrade", *missing, env=APT_ENV)
    if not ctx.restore:
        a.admin_hash = hash_password(ctx.runner, ctx.package, a.admin_password)
        a.admin_password = ""
    new = ctx.path(common.CONF_NEW)
    if os.path.exists(new):
        shutil.rmtree(new)          # left over from a run that stopped before the rename
    os.makedirs(new)
    os.chmod(new, 0o700)
    manifest = Manifest(os.path.join(new, "manifest"))
    manifest.record("dir", common.CONF_DIR)
    for name in missing:
        manifest.record("package", name)
    conf = InstallConf.from_answers(os.path.join(new, "install.conf"), a)

    def keep(name, text, mode):
        common.write_file("/", os.path.join(new, name), text, mode)

    if a.proxied:
        keep("proxy-ranges", "".join(r + "\n" for r in a.proxy_ranges), 0o644)
    if ctx.restore:
        for name, mode in (("web.env", 0o640), ("web.crt", 0o644), ("web.key", 0o600), ("proxy-ca.pem", 0o644)):
            source = os.path.join(ctx.restore, "etc", name)
            if os.path.exists(source):
                shutil.copyfile(source, os.path.join(new, name))
                os.chmod(os.path.join(new, name), mode)
        inner = os.path.join(new, "restore")
        os.makedirs(inner)
        os.chmod(inner, 0o700)
        for name in ("database.sql", "dynamic-security.json", "dongle.key", "dongle.crt"):
            shutil.copyfile(os.path.join(ctx.restore, name), os.path.join(inner, name))
            os.chmod(os.path.join(inner, name), 0o600)
    else:
        if a.cert_way == 1:
            keep("web.crt", a.cert_pem, 0o644)
            keep("web.key", a.key_pem, 0o600)
        if a.proxy_ca:
            keep("proxy-ca.pem", a.proxy_ca, 0o644)
    conf.save()
    manifest.record("step", 1)       # listed before the rename: a run cut right after it does not repeat step 1
    os.rename(new, ctx.path(common.CONF_DIR))
    ctx.manifest = Manifest(ctx.path(common.MANIFEST))
    common.remove_file(ctx.root, common.DRAFT)     # install.conf holds the answers from here on


# ---- step 2 and 7: the firewall ---------------------------------------------------------------------------------

def apply_rules(ctx, plan):
    """Records every rule of the plan before the first is added, so a cut run makes the rest."""
    for command in plan:
        ctx.manifest.record("rule", list(command.argv))
    for command in plan:
        ctx.check(*command.argv)


def ipv6_firewall(ctx):
    return "IPV6=no" not in common.read_text(ctx.root, "/etc/default/ufw", "")


def check_chains(ctx):
    """The running chains hold the limits."""
    for program, chain, family in (("iptables", "ufw-before-input", 4), ("ip6tables", "ufw6-before-input", 6)):
        if family == 6 and not ipv6_firewall(ctx):
            continue
        held = ctx.check(program, "-S", chain).out
        for port, _ in firewall.limit_ports(ctx.answers):
            if "msb%dn%d" % (family, port) not in held:
                raise Stop("the firewall did not load the limits of port %d (%s -S %s)" % (port, program, chain))


def write_rules_files(ctx):
    """The ping line and the block of limits in both before.rules files. Returns the old texts of those it changed."""
    changed = {}
    for name, family in ((common.BEFORE_RULES, 4), (common.BEFORE6_RULES, 6)):
        old = common.read_text(ctx.root, name)
        if old is None:
            raise Stop("%s is missing: ufw is not installed as expected" % name)
        new = firewall.drop_ping(old)
        if new != old:
            ctx.manifest.record("ping", name)
        new = firewall.insert_block(new, firewall.limit_block(family, ctx.answers))
        if new != old:
            ctx.manifest.record("block", name)
            common.write_file(ctx.root, name, new, 0o640)
            changed[name] = old
    return changed


def load_firewall(ctx, changed):
    """`ufw enable` or reload; where the new rules do not load, the old files come back."""
    try:
        if not firewall.active(ctx.runner):
            ctx.manifest.record("ufw-enabled", True)
            ctx.check("ufw", "--force", "enable")
        elif changed:
            ctx.check("ufw", "reload")
        check_chains(ctx)
    except Stop:
        for name, old in changed.items():
            common.write_file(ctx.root, name, old, 0o640)
        ctx.runner.run(["ufw", "reload"])
        raise


def step2_firewall(ctx):
    """Closes the firewall before anything that listens is installed. SSH's configuration is not touched."""
    rules = firewall.status(ctx.runner)
    apply_rules(ctx, firewall.plan_rules(rules, ctx.answers, ctx.manifest, "ssh"))
    if 'DEFAULT_INPUT_POLICY="DROP"' not in common.read_text(ctx.root, "/etc/default/ufw", ""):
        ctx.manifest.record("ufw-default", True)
        ctx.check("ufw", "default", "deny", "incoming")
    load_firewall(ctx, write_rules_files(ctx))


# ---- step 3 --------------------------------------------------------------------------------------------------------

def step3_software(ctx):
    """Packages, the user msbweb, web.env, the database, its schema and the administrator."""
    a = ctx.answers
    install_packages(ctx, PACKAGES + (("certbot",) if a.cert_way == 2 else ()))
    for module in ("libnginx-mod-stream", "libnginx-mod-http-headers-more-filter"):
        if not installed(ctx.runner, module):
            raise Stop("the package %s could not be installed for this machine's nginx" % module)
    if not ctx.runner.run(["getent", "passwd", "msbweb"]).ok:
        ctx.manifest.record("user", "msbweb")
        ctx.check("useradd", "--system", "--user-group", "--no-create-home", "--home-dir", "/nonexistent",
                  "--shell", "/usr/sbin/nologin", "msbweb")
    ctx.check("chown", "root:msbweb", ctx.path(common.CONF_DIR))
    os.chmod(ctx.path(common.CONF_DIR), 0o750)

    values = read_env(ctx.root)
    if not values:
        values = {"DB_PASSWORD": secrets.token_hex(24), "WEB_NAME": a.web_name, "REPLY_TEXT": a.reply_text}
        values.update(mail_values(a.mail))
    ctx.manifest.record("file", common.WEB_ENV)
    write_env(ctx, values)
    conf = InstallConf.load(ctx.path(common.INSTALL_CONF))
    if conf.values.get("mail"):
        conf.values["mail"] = None          # the account is in web.env from here on
        conf.save()

    create_database(ctx, values["DB_PASSWORD"])
    dump = ctx.path(common.RESTORE_DIR + "/database.sql")
    if ctx.restore:
        if not ctx.manifest.has("restored", "database"):
            # A load that was cut is done again from the start; the web app has not run yet.
            mariadb(ctx, "DROP DATABASE msb; CREATE DATABASE msb CHARACTER SET utf8mb4;\n")
            with open(dump, encoding="utf-8", errors="surrogateescape") as f:
                mariadb(ctx, f.read(), "msb")
            apply_schema(ctx)
            forget_waiting(ctx)
            ensure_push_key(ctx)
            ctx.manifest.record("restored", "database")
        return
    apply_schema(ctx)
    ensure_push_key(ctx)
    if a.admin_hash:
        add_administrator(ctx, a.admin_user, a.admin_email, a.admin_hash)
        a.admin_hash = ""
        conf.values["admin_hash"] = ""
        conf.save()


# ---- step 4 --------------------------------------------------------------------------------------------------------

def dongle_certificate(ctx):
    """The dongle ports' own key and certificate: ECDSA P-256, an empty subject and one SAN for the web app, so it
    names neither the server nor its operator. The dongle pins the key and reads no field."""
    for name in (common.MOSQUITTO_MSB,):
        ctx.manifest.record("dir", name)
        common.make_dir(ctx.root, name, 0o755)
    key, cert = ctx.path(common.DONGLE_KEY), ctx.path(common.DONGLE_CRT)
    ctx.manifest.record("file", common.DONGLE_KEY)
    ctx.manifest.record("file", common.DONGLE_CRT)
    if ctx.restore:
        for name in ("dongle.key", "dongle.crt"):
            shutil.copyfile(ctx.path(common.RESTORE_DIR + "/" + name),
                            ctx.path(common.MOSQUITTO_MSB + "/" + name))
    elif not (os.path.exists(key) and os.path.exists(cert)):
        ctx.check("openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes",
                  "-days", "36500", "-subj", "/", "-addext", "subjectAltName=critical,IP:127.0.0.1",
                  "-addext", "basicConstraints=critical,CA:TRUE", "-addext",
                  "keyUsage=critical,digitalSignature,keyCertSign", "-keyout", key, "-out", cert)
    ctx.check("chown", "root:mosquitto", key)
    os.chmod(key, 0o640)
    os.chmod(cert, 0o644)


def public_pem(ctx, key_name=common.DONGLE_KEY):
    return ctx.check("openssl", "pkey", "-in", ctx.path(key_name), "-pubout").out


def connection_line(answers, key_pem):
    """msb1;<dongle name>;<broker port>;<sign-up port>;<key>[;<spare>] (design 7.3). key_pem is the PUBLIC KEY block
    of the dongle key; its body is the base64 of the DER the line carries."""
    lines = [line.strip() for line in key_pem.strip().splitlines()]
    if len(lines) < 3 or lines[0] != "-----BEGIN PUBLIC KEY-----" or lines[-1] != "-----END PUBLIC KEY-----":
        raise Stop("the dongle's public key could not be read")
    parts = ["msb1", answers.dongle_name, str(answers.broker_port), str(answers.enrol_port), "".join(lines[1:-1])]
    if answers.spare_key:
        parts.append(answers.spare_key.strip())
    line = ";".join(parts)
    if len(line) > 400:
        raise Stop("the connection line is longer than 400 characters")
    return line


def broker_files(ctx):
    """[(machine path, text, mode)] of the broker's configuration (design 9.2), written by mosquitto.py."""
    broker = ctx.broker()
    try:
        plugin = broker.find_plugin(ctx.root)
    except FileNotFoundError as error:
        raise Stop(str(error))
    if ctx.root != "/":
        plugin = "/" + os.path.relpath(plugin, ctx.root)      # the file names the machine's path, not the test's
    paths = broker.Paths(plugin=plugin, dynsec=common.DYNSEC, cert=common.DONGLE_CRT, key=common.DONGLE_KEY,
                         dongle_port=common.LOOPBACK_BROKER_PORT, local_port=common.LOOPBACK_APP_BROKER_PORT)
    return [(common.MOSQUITTO_CONF, broker.render_conf(paths), 0o644),
            (common.MOSQUITTO_DROPIN, broker.render_dropin(), 0o644)]


APPARMOR_RULES = """# Mini Split Buddy cloud gateway, written by the installer. The packaged profile lets mosquitto read only
# its own folders; these lines add the dongle ports' certificate and key, and the dynamic security file, which the
# plugin rewrites through <file>.new.
/etc/mosquitto/msb/ r,
/etc/mosquitto/msb/* r,
/var/lib/mosquitto/dynamic-security.json rw,
/var/lib/mosquitto/dynamic-security.json.new rw,
"""


def broker_apparmor(ctx):
    """Where Ubuntu's AppArmor profile for mosquitto is present, adds the gateway's files to it through the profile's
    own local include and loads the profile again; without it the broker cannot read them and does not start."""
    if not os.path.exists(ctx.path(common.MOSQUITTO_APPARMOR)):
        return
    keep_original(ctx, common.MOSQUITTO_APPARMOR_LOCAL)
    put(ctx, common.MOSQUITTO_APPARMOR_LOCAL, APPARMOR_RULES, 0o644)
    ctx.check("apparmor_parser", "-r", common.MOSQUITTO_APPARMOR)


def check_broker(ctx, password):
    """The running broker behaves as the gateway needs it (mosquitto.check_refusals), tried with disposable logins.
    The web app must be stopped."""
    failed = ctx.broker().check_refusals("127.0.0.1", common.LOOPBACK_BROKER_PORT, ctx.path(common.DONGLE_CRT),
                                         password, common.LOOPBACK_APP_BROKER_PORT)
    if failed:
        raise Stop("the broker does not refuse what it must: %s" % "; ".join(failed))


def broker_faults(ctx):
    """What in the configuration mosquitto reads, the files it includes with it, keeps the gateway from working as it
    must: retained messages switched off (the broker then drops whoever clears one, and no dongle could be removed), or
    persistence switched on (they would outlive a restart). [(file, setting)]."""
    unwanted = {("retain_available", "false"), ("retain_available", "0"), ("persistence", "true"),
                ("persistence", "1")}
    faults, seen, waiting = [], set(), [common.MOSQUITTO_CONF]
    while waiting:
        name = waiting.pop(0)
        if name in seen:
            continue
        seen.add(name)
        for line in (common.read_text(ctx.root, name, "") or "").splitlines():
            words = line.split()
            if len(words) < 2 or words[0].startswith("#"):
                continue
            if words[0] == "include_dir":
                folder = line.split(None, 1)[1].strip().rstrip("/")
                if os.path.isdir(ctx.path(folder)):
                    waiting += [folder + "/" + entry for entry in sorted(os.listdir(ctx.path(folder)))
                                if entry.endswith(".conf")]
            elif (words[0], words[1]) in unwanted:
                faults.append((name, words[0] + " " + words[1]))
    return faults


def step4_broker(ctx):
    dongle_certificate(ctx)
    values = read_env(ctx.root)
    if not values.get("BROKER_PASSWORD"):
        values["BROKER_PASSWORD"] = secrets.token_hex(24)
    values["CONNECTION_LINE"] = connection_line(ctx.answers, public_pem(ctx))
    write_env(ctx, values)

    keep_original(ctx, common.MOSQUITTO_CONF)
    for name, text, mode in broker_files(ctx):
        put(ctx, name, text, mode)
    ctx.manifest.record("file", common.DYNSEC)
    common.make_dir(ctx.root, os.path.dirname(common.DYNSEC), 0o755)
    ctx.check("chown", "mosquitto:mosquitto", ctx.path(os.path.dirname(common.DYNSEC)))
    if ctx.restore:
        # Stopped first: on a resumed restore it runs, and could write its own list over the file.
        ctx.check("systemctl", "stop", "mosquitto")
        shutil.copyfile(ctx.path(common.RESTORE_DIR + "/dynamic-security.json"), ctx.path(common.DYNSEC))
        # A backup of an earlier version holds no client id for the web app's login.
        ctx.broker().bind_web_client(ctx.path(common.DYNSEC), ctx.broker().APP_CLIENT_ID)
    elif not os.path.exists(ctx.path(common.DYNSEC)):
        ctx.broker().init_dynsec(ctx.path(common.DYNSEC), values["BROKER_PASSWORD"])
    ctx.check("chown", "mosquitto:mosquitto", ctx.path(common.DYNSEC))
    if os.path.exists(ctx.path(common.DYNSEC)):
        os.chmod(ctx.path(common.DYNSEC), 0o600)
    broker_apparmor(ctx)
    ctx.check("systemctl", "daemon-reload")
    ctx.check("systemctl", "enable", "mosquitto")
    ctx.check("systemctl", "restart", "mosquitto")
    # The check logs in as the web app: one that already runs (a resumed install) would be thrown out by it.
    ctx.runner.run(["systemctl", "stop", "msb-web"])
    check_broker(ctx, values["BROKER_PASSWORD"])


MARIADB_ORIGIN = "deb.mariadb.org"
UNATTENDED_TEXT = """// Written by the Mini Split Buddy installer: MariaDB's own repository is updated automatically, too.
Unattended-Upgrade::Origins-Pattern { "site=deb.mariadb.org"; };
"""


def apt_files(ctx):
    """[(machine path, text, mode)] of the automatic updates: only where MariaDB comes from its own repository, which
    the distribution's settings leave out."""
    policy = ctx.runner.run(["apt-cache", "policy", "mariadb-server"])
    if not policy.ok or MARIADB_ORIGIN not in policy.out:
        return []
    return [(common.UNATTENDED, UNATTENDED_TEXT, 0o644)]


# ---- step 5 --------------------------------------------------------------------------------------------------------

def package_version(package):
    try:
        with open(os.path.join(package, "VERSION"), encoding="ascii") as f:
            return f.read().strip()
    except OSError:
        raise Stop("%s holds no VERSION file: install from an archive of tools/pack_server.py" % package)


def install_code(ctx, version):
    """Copies the release to /opt/msb-cloud/<version>."""
    target = common.OPT_DIR + "/" + version
    ctx.manifest.record("dir", common.OPT_DIR)
    real = ctx.path(target)
    if os.path.realpath(ctx.package) == os.path.realpath(real):
        return
    if os.path.exists(real):
        shutil.rmtree(real)
    os.makedirs(ctx.path(common.OPT_DIR), exist_ok=True)
    os.chmod(ctx.path(common.OPT_DIR), 0o755)
    temp = real + ".new"
    if os.path.exists(temp):
        shutil.rmtree(temp)
    shutil.copytree(ctx.package, temp, ignore=shutil.ignore_patterns("__pycache__", "tests"))
    for folder, _, files in os.walk(temp):
        os.chmod(folder, 0o755)
        for name in files:
            full = os.path.join(folder, name)
            runs = os.path.basename(folder) == "setup" and (name.startswith("msb-") or name in ("install", "upgrade"))
            os.chmod(full, 0o755 if runs else 0o644)
    os.rename(temp, real)


def point_current(ctx, version):
    """Moves the `current` link in one step."""
    link = ctx.path(common.CURRENT)
    temp = link + ".new"
    if os.path.lexists(temp):
        os.unlink(temp)
    os.symlink(common.OPT_DIR + "/" + version, temp)
    os.replace(temp, link)


def healthy(ctx, tries=30, wait=1.0, ready_tries=300):
    """Asks the web app's health over its socket until its start-up work has run through ("ready"): `tries` answers may
    fail, and `ready_tries` may say that the work still runs (it brings every dongle's login into step)."""
    argv = ["curl", "-fsS", "--max-time", "5", "--unix-socket", "/run/msb-web/web.sock",
            "http://localhost/api/v1/health"]
    failed = waiting = 0
    while True:
        result = ctx.runner.run(argv)
        if result.ok:
            try:
                if json.loads(result.out).get("ready") is True:
                    return True
            except (ValueError, AttributeError):
                pass
            waiting += 1
        else:
            failed += 1
        if failed >= tries or waiting >= ready_tries:
            return False
        time.sleep(wait)


def step5_web(ctx):
    version = package_version(ctx.package)
    install_code(ctx, version)
    point_current(ctx, version)
    common.make_dir(ctx.root, common.STATE_DIR, 0o755)
    ctx.manifest.record("dir", common.STATE_DIR)
    put(ctx, common.WEB_UNIT, render.web_unit(), 0o644)
    ctx.check("systemctl", "daemon-reload")
    ctx.check("systemctl", "enable", "msb-web")
    ctx.check("systemctl", "restart", "msb-web")
    if not healthy(ctx):
        raise Stop("the web app does not answer")
    if ctx.restore:
        shutil.rmtree(ctx.path(common.RESTORE_DIR))


# ---- step 6 --------------------------------------------------------------------------------------------------------

def load_nginx(ctx, text):
    """Puts a whole nginx.conf in place; where the test or the start fails, the previous one comes back."""
    previous = common.read_text(ctx.root, common.NGINX_CONF)
    put(ctx, common.NGINX_CONF, text, 0o644)
    test = ctx.runner.run(["nginx", "-t"])
    if test.ok:
        ctx.check("systemctl", "enable", "nginx")
        test = ctx.runner.run(["systemctl", "restart", "nginx"])
    if not test.ok:
        if previous is not None:
            common.write_file(ctx.root, common.NGINX_CONF, previous, 0o644)
            ctx.runner.run(["systemctl", "restart", "nginx"])
        raise Stop("nginx refuses the new configuration; the previous one is back:\n%s" % (test.err or test.out))


def step6_nginx(ctx):
    a = ctx.answers
    keep_original(ctx, common.NGINX_CONF)
    common.make_dir(ctx.root, common.STATE_DIR, 0o755)
    put(ctx, common.ERROR_FILE, render.error_body(a), 0o644)
    ranges = a.proxy_ranges if a.proxied else []
    put(ctx, common.PROXY_GEO, render.proxy_geo(ranges), 0o644)
    if a.cert_way == 2:
        common.make_dir(ctx.root, common.ACME_ROOT, 0o755)
        install_packages(ctx, ("certbot",))     # the certificate's way may have changed since step 3
        load_nginx(ctx, render.nginx_http80(a))
        apply_rules(ctx, firewall.plan_rules(firewall.status(ctx.runner), a, ctx.manifest, "acme"))
        ctx.manifest.record("certbot", a.web_name)
        ctx.check("certbot", "certonly", "--webroot", "-w", common.ACME_ROOT, "-d", a.web_name, "--email", a.le_email,
                  "--agree-tos", "--non-interactive", "--keep-until-expiring")
        put(ctx, common.RENEW_HOOK, render.renewal_hook(), 0o755)
    load_nginx(ctx, render.nginx_conf(a))


# ---- step 7 --------------------------------------------------------------------------------------------------------

def step7_open(ctx):
    rules = firewall.status(ctx.runner)
    if ctx.answers.proxied:
        for command in firewall.adopted_web(rules, ctx.answers.proxy_ranges, ctx.manifest):
            ctx.manifest.record("adopted", list(command.argv))
    apply_rules(ctx, firewall.plan_rules(rules, ctx.answers, ctx.manifest, "public"))


# ---- step 8 --------------------------------------------------------------------------------------------------------

def programs(a):
    names = common.PROGRAMS_ALWAYS
    if a.cert_way == 1:
        names += common.PROGRAMS_PASTED_CERT
    if a.proxied:
        names += common.PROGRAMS_PROXIED
    return names


def link_programs(ctx):
    for name in programs(ctx.answers):
        where = common.SBIN + "/" + name
        target = common.CURRENT + "/setup/" + name
        real = ctx.path(where)
        if os.path.islink(real) and os.readlink(real) == target:
            continue
        if os.path.lexists(real) and not ctx.manifest.has("link", where):
            raise Stop("%s exists and is not the installer's" % where)
        ctx.manifest.record("link", where)
        os.makedirs(os.path.dirname(real), exist_ok=True)
        if os.path.lexists(real):
            os.unlink(real)
        os.symlink(target, real)


def install_timers(ctx):
    units = render.timer_units(ctx.answers)
    for name, text in units.items():
        put(ctx, common.UNIT_DIR + "/" + name, text, 0o644)
    ctx.check("systemctl", "daemon-reload")
    for name in units:
        if name.endswith(".timer"):
            ctx.check("systemctl", "enable", "--now", name)


def step8_tools(ctx):
    link_programs(ctx)
    source = os.path.join(ctx.package, "update_key.pem")
    if os.path.exists(source):
        with open(source, encoding="ascii") as f:
            ctx.manifest.record("file", common.UPDATE_KEY)
            common.write_file(ctx.root, common.UPDATE_KEY, f.read(), 0o644)
    else:
        ctx.say("This archive holds no server update key: msb-upgrade will not work on this installation until it is "
                "installed again from a release that holds one.")
    install_timers(ctx)
    for name, text, mode in apt_files(ctx):
        put(ctx, name, text, mode)
    from . import leftovers
    try:
        leftovers.clean(ctx)
    except (Stop, OSError) as error:
        ctx.warn("Old web server files: %s" % error)


# ---- step 9 --------------------------------------------------------------------------------------------------------

def check_listeners(ctx):
    """Problems with what listens beyond loopback."""
    from . import checks
    a = ctx.answers
    allowed = set(a.ssh_ports) | {80, 443, a.broker_port, a.enrol_port}
    problems, seen = [], set()
    for protocol, address, port in checks.listeners(ctx.runner):
        if checks.is_loopback(address):
            continue
        if protocol == "tcp":
            seen.add(port)
            if port not in allowed:
                problems.append("something listens on TCP port %d" % port)
        elif port not in (68, 546):
            problems.append("something listens on UDP port %d" % port)
    problems += ["nothing listens on port %d" % p for p in (80, 443, a.broker_port, a.enrol_port) if p not in seen]
    return problems


def probe(ctx):
    """The probes of design 4.2 from the machine itself. Returns what did not behave."""
    a = ctx.answers
    problems = check_listeners(ctx)

    def curl(*words):
        return ctx.runner.run(["curl", "-sS", "-k", "-i", "--max-time", "10"] + list(words))

    if curl("http://127.0.0.1/").out:
        problems.append("port 80 answers something")
    wrong = curl("--resolve", "wrong.invalid:443:127.0.0.1", "https://wrong.invalid/")
    if wrong.ok or wrong.out:
        problems.append("port 443 answers a name that is not the server's")
    foreign = curl("--resolve", "wrong.invalid:%d:127.0.0.1" % a.enrol_port,
                   "https://wrong.invalid:%d/" % a.enrol_port)
    if foreign.ok or foreign.out:
        problems.append("the sign-up port answers a name that is not the server's")
    page = curl("--resolve", "%s:443:127.0.0.1" % a.web_name, "https://%s/msb-probe-not-there" % a.web_name)
    head, _, body = page.out.replace("\r\n", "\n").partition("\n\n")
    lines = head.split("\n")
    if "Server: %s" % a.reply_text not in lines:
        problems.append("the website's reply does not carry the reply text as its Server header")
    if body.strip() != a.reply_text:
        problems.append("an unknown page's body is not the reply text")
    lower = head.lower()
    if any(word in lower for word in ("nginx", "python", "aiohttp", "mosquitto")):
        problems.append("a reply names the software")
    return problems


def step9_verify(ctx):
    problems = probe(ctx)
    for problem in problems:
        ctx.warn("Check failed: %s." % problem)
    if not problems:
        ctx.say("The checks from this machine passed.")


# ---- step 10 -------------------------------------------------------------------------------------------------------

def step10_ssh(ctx):
    """Very last: SSH without passwords where a key is proven to work, then the SSH limit, where it was asked for.
    msb-ssh-limit tests the connection again itself."""
    from . import ssh
    a = ctx.answers
    ssh.harden(ctx, ssh.login_user(), a.from_value)
    if not a.ssh_sources:
        return
    result = ctx.runner.run([common.SBIN + "/msb-ssh-limit", "--from", a.from_value] + list(a.ssh_sources))
    ctx.say((result.out + result.err).strip())
    if not result.ok:
        ctx.say("SSH was left as it was. Set the limit later with: sudo msb-ssh-limit --from \"$SSH_CONNECTION\" %s"
                % " ".join(a.ssh_sources))


STEPS = (step1_record, step2_firewall, step3_software, step4_broker, step5_web, step6_nginx, step7_open, step8_tools,
         step9_verify, step10_ssh)


def resume_point(manifest):
    """The number of the first step that has not finished (1 to 11; 11: all done)."""
    for number in range(1, len(STEPS) + 1):
        if not manifest.has("step", number):
            return number
    return len(STEPS) + 1


# What each step is called on the screen, and the service whose log tells more where it fails.
STEP_NAMES = ("Preparing", "Closing the firewall", "Installing software (a few minutes)",
              "Setting up the dongle connection", "Starting the web app", "Setting up the website",
              "Opening the firewall ports", "Installing the maintenance programs", "Checking that it works",
              "Finishing")
STEP_SERVICES = {4: "mosquitto", 5: "msb-web", 6: "nginx"}


def failed_service(number, error):
    """The service whose log says why a step failed, or None where no service is involved."""
    if isinstance(error, common.CommandError):
        if error.argv[0] == "systemctl" and error.argv[-1] in SERVICES + ("mariadb",):
            return error.argv[-1]
        return error.argv[0] if error.argv[0] in ("nginx", "mariadb") else None
    return STEP_SERVICES.get(number) if isinstance(error, Stop) else None


def failure_text(ctx, number, error):
    """What failed (with the failing command's own output), where to look, and how to go on."""
    lines = ["step %d of %d (%s) failed: %s" % (number, len(STEPS), STEP_NAMES[number - 1], error)]
    service = failed_service(number, error)
    if service:
        lines.append("To see why: journalctl -u %s" % service)
    if ctx.manifest.entries or os.path.exists(ctx.path(common.MANIFEST)):
        login = " but the MariaDB administrator login" if ctx.answers.db_admin else ""
        lines.append("Run the same command again: it goes on from here and asks nothing again%s (press Enter at the "
                     "summary)." % login)
    elif ctx.restore:
        lines.append("Run the same command again.")
    else:
        lines.append("Run the same command again: your answers are kept; only the password (and a private key that "
                     "was pasted) is asked again.")
    return "\n".join(lines)


# ---- the end screen ------------------------------------------------------------------------------------------------

def arrived(ctx, value):
    return value in common.read_text(ctx.root, "/run/msb-web/setup-check", "").split()


def end_screen(ctx, tries=600, wait=1.0):
    """What the person has now, how a dongle gets there, and the check of the public way: the person opens an address
    with a random value in it; the web app writes each value that arrives on GET /setup-check/<value> into
    /run/msb-web/setup-check, which is read here, and sends the browser on to the sign-in page. The install is finished
    already, so nothing depends on the visit. Returns True when it arrived."""
    a = ctx.answers
    ctx.say("")
    ctx.good("Installed.")
    ctx.say("")
    ctx.say("  Your website   https://%s" % a.web_name)
    ctx.say("  Sign in as     %s" % a.admin_user)
    ctx.say("")
    # One paste links a dongle: the website's line
    # carries this server's name, ports, keys and a one-time token, so nothing else has to be given to the dongle.
    ctx.say("To add a dongle: sign in, press \"Add a dongle\", copy the line it shows, paste it into the dongle "
            "(its settings, Cloud link) and press Link.")
    ctx.say("")
    ctx.say("Optional, any time later:")
    ctx.say("  sudo msb-mail        e-mail for password resets")
    ctx.say("  sudo msb-backup      a backup; copy it to another computer")
    ctx.say("  sudo msb-newkey --spare '<line>'")
    ctx.say("                       a spare server key; add it before you add dongles (dongles added before have to "
            "be added again to learn it). Make it on another computer with tools/make_cloud_key.py")
    ctx.say("  sudo msb-ssh-limit --from \"$SSH_CONNECTION\" '<address or range> ...'")
    ctx.say("                       limit SSH to your own addresses")
    ctx.say("  sudo msb-ssh-harden --from \"$SSH_CONNECTION\"")
    ctx.say("                       turn SSH password sign-in off (done at install where your key is proven)")
    ctx.say("  sudo msb-signup on|off|status")
    ctx.say("                       whether people can make accounts (closed at first)")
    ctx.say("  sudo msb-release <MAC or id>")
    ctx.say("                       free a dongle that another account holds")
    ctx.say("  sudo msb-release --account <user>")
    ctx.say("                       list an account's dongles and free one (a dongle's name is random: its MAC does "
            "not give it)")
    ctx.say("  sudo msb-totp off    turn your second factor off where the authenticator is lost")
    ctx.say("  sudo msb-upgrade     a newer server version")
    ctx.say("  sudo msb-uninstall   remove the gateway")
    if a.proxied:
        ctx.say("  sudo msb-ranges      compare Cloudflare's address ranges with the ones in use")
    value = secrets.token_hex(16)
    ctx.say("")
    ctx.say("Open this address in a browser now, to check the way to this server from outside:")
    ctx.say("  https://%s/setup-check/%s" % (a.web_name, value))
    for _ in range(tries):
        if arrived(ctx, value):
            ctx.good("Your visit arrived.")
            return True
        time.sleep(wait)
    look = ("Check the Cloudflare SSL mode (Full or Full (strict)) and the DNS record" if a.proxied else
            "Check the DNS record and that port 443 reaches this server")
    ctx.warn("No visit arrived yet. %s; open the address again; press Enter to stop waiting (the install is complete "
             "either way)." % look)
    ctx.io.drop_typed()
    while not ctx.io.entered():
        if arrived(ctx, value):
            ctx.good("Your visit arrived.")
            return True
        time.sleep(wait)
    return False


def run(answers, runner, root="/", restore=None, package=PACKAGE, io=None, broker_setup=None):
    """Performs the steps that are not done yet, then the end screen. A finished install is left as it is."""
    ctx = Run(answers=answers, runner=runner, root=root, restore=restore, package=package, io=io,
              broker_setup=broker_setup)
    ctx.manifest = Manifest(common.path(root, common.MANIFEST))
    if os.path.isdir(common.path(root, common.RESTORE_DIR)):
        ctx.restore = common.path(root, common.RESTORE_DIR)      # a resumed restore needs no archive
    first = resume_point(ctx.manifest)
    app = os.path.join(package, "app")
    if app not in sys.path:
        sys.path.insert(0, app)
    for number, step in enumerate(STEPS, 1):
        if number < first:
            continue
        ctx.say("[%d/%d] %s" % (number, len(STEPS), STEP_NAMES[number - 1]))
        try:
            step(ctx)
        except (Stop, OSError) as error:
            raise Stop(failure_text(ctx, number, error)) from error
        ctx.manifest.record("step", number)
        ctx.good("done")
    ctx.manifest.record("state", "finished")
    if ctx.io and first <= len(STEPS):
        end_screen(ctx)
    return ctx
