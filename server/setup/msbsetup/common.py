# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# What the installer and the maintenance programs share: the one place system commands are run from, the manifest of
# what the installer made, the stored answers, file writing, and the paths of design 9.1.
#
# Every path is given as it is on the machine ("/etc/msb-cloud/web.env") and turned into a real one with path(root, p),
# so that the tests run the whole installer against a temporary folder and a runner that only records commands.
import contextlib
import dataclasses
import fcntl
import json
import os
import subprocess

# The machine's paths (design 9.1).
CONF_DIR = "/etc/msb-cloud"
CONF_NEW = "/etc/msb-cloud.new"          # CONF_DIR is made here and renamed in one step (design 10.4 step 1)
MANIFEST = CONF_DIR + "/manifest"
INSTALL_CONF = CONF_DIR + "/install.conf"
WEB_ENV = CONF_DIR + "/web.env"
UPDATE_KEY = CONF_DIR + "/update_key.pem"
WEB_CRT = CONF_DIR + "/web.crt"
WEB_KEY = CONF_DIR + "/web.key"
PROXY_RANGES = CONF_DIR + "/proxy-ranges"
PROXY_GEO = CONF_DIR + "/proxy-ranges.geo"
PROXY_CA = CONF_DIR + "/proxy-ca.pem"
RESTORE_DIR = CONF_DIR + "/restore"
# The answers of a first install that has not reached step 1 (questions.Draft); outside CONF_DIR, so that the clean
# server check does not take it for an installation.
DRAFT = "/var/lib/msb-cloud-draft.json"
OPT_DIR = "/opt/msb-cloud"
CURRENT = OPT_DIR + "/current"
SBIN = "/usr/local/sbin"
STATE_DIR = "/var/lib/msb-cloud"          # notices.json, the error page and the ACME folder
NOTICES = STATE_DIR + "/notices.json"
# Held by an upgrade from before its backup until it is kept or undone, and by each program that changes what the
# rollback would put back.
UPGRADE_LOCK = "/run/msb-upgrade.lock"
LOCK_ENV = "MSB_UPGRADE_LOCK_FD"          # the held lock's descriptor, from msb-upgrade to setup/upgrade
# There while an upgrade checks the new version: the web app then serves nobody from outside (msbweb.config).
MAINTENANCE = "/run/msb-maintenance"
UPGRADE_ANSWERS = STATE_DIR + "/upgrade-answers.json"   # what msb-upgrade was told, for a rerun after a rollback
ERROR_FILE = STATE_DIR + "/e"             # body of every nginx error reply (design 4.2)
ACME_ROOT = STATE_DIR + "/acme"
BACKUP_DIR = "/var/backups/msb-cloud"
NGINX_CONF = "/etc/nginx/nginx.conf"
MOSQUITTO_DIR = "/etc/mosquitto"
MOSQUITTO_CONF = MOSQUITTO_DIR + "/mosquitto.conf"
MOSQUITTO_MSB = MOSQUITTO_DIR + "/msb"
DONGLE_KEY = MOSQUITTO_MSB + "/dongle.key"
DONGLE_CRT = MOSQUITTO_MSB + "/dongle.crt"
DYNSEC = "/var/lib/mosquitto/dynamic-security.json"
WEB_UNIT = "/etc/systemd/system/msb-web.service"
UNIT_DIR = "/etc/systemd/system"
MOSQUITTO_DROPIN = "/etc/systemd/system/mosquitto.service.d/msb.conf"
# Ubuntu confines mosquitto with an AppArmor profile that reads only its own folders; this is the profile's
# documented place for site additions (it is included from /etc/apparmor.d/mosquitto).
MOSQUITTO_APPARMOR = "/etc/apparmor.d/mosquitto"
MOSQUITTO_APPARMOR_LOCAL = "/etc/apparmor.d/local/mosquitto"
UNATTENDED = "/etc/apt/apt.conf.d/52msb-unattended-upgrades"
BEFORE_RULES = "/etc/ufw/before.rules"
BEFORE6_RULES = "/etc/ufw/before6.rules"
RENEW_HOOK = "/etc/letsencrypt/renewal-hooks/deploy/msb-cloud-reload"

# The msb-* programs linked into SBIN (design 9.1). msb-cert and msb-certcheck only with a pasted certificate,
# msb-ranges only behind a proxy (design 10.4 step 8).
PROGRAMS_ALWAYS = ("msb-backup", "msb-restore", "msb-newkey", "msb-upgrade", "msb-mail", "msb-ssh-limit",
                   "msb-uninstall", "msb-release", "msb-signup", "msb-totp", "msb-ssh-harden")
PROGRAMS_PASTED_CERT = ("msb-cert", "msb-certcheck")
PROGRAMS_PROXIED = ("msb-ranges",)

LOOPBACK_BROKER_PORT = 18883              # dongle listener of mosquitto, behind nginx
LOOPBACK_ENROL_PORT = 18884
LOOPBACK_WEB_PORT = 18443
LOOPBACK_APP_BROKER_PORT = 1883           # the web app's own listener


class Stop(Exception):
    """The run ends here; the message is what the person reads."""


class CommandError(Stop):
    """A command that had to succeed did not."""

    def __init__(self, argv, result):
        self.argv = list(argv)
        self.result = result
        text = (result.err or result.out or "").strip()
        super().__init__("'%s' failed (exit %d)%s" % (" ".join(argv), result.code, ": " + text if text else ""))


@dataclasses.dataclass
class Result:
    code: int = 0
    out: str = ""
    err: str = ""

    @property
    def ok(self):
        return self.code == 0


class Runner:
    """Runs system commands. Nothing else in the installer starts a program, so the tests see every effect."""

    def run(self, argv, input=None, env=None):
        """Runs argv and returns its Result; a program that is not there gives exit code 127."""
        full_env = dict(os.environ, LC_ALL="C.UTF-8")
        if env:
            full_env.update(env)
        try:
            done = subprocess.run(list(argv), input=input, env=full_env, text=True, errors="surrogateescape",
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                  stdin=subprocess.DEVNULL if input is None else None)
        except FileNotFoundError:
            return Result(127, "", "%s: not found" % argv[0])
        return Result(done.returncode, done.stdout, done.stderr)

    def check(self, argv, input=None, env=None):
        """run(), raising CommandError when the command fails."""
        result = self.run(argv, input=input, env=env)
        if not result.ok:
            raise CommandError(argv, result)
        return result


def path(root, name):
    """The real path of the machine path `name` under `root` ("/" on a real machine)."""
    return os.path.join(root, name.lstrip("/")) if root != "/" else name


@contextlib.contextmanager
def exclusive(root, inherited=False):
    """One at a time, between processes: an upgrade, and the programs whose change its rollback would undo. Nobody
    waits: a change made later would be lost without a word, so it is refused. Gives the lock's descriptor.
    inherited=True (setup/upgrade only): the descriptor that msb-upgrade left for the program it became is taken over,
    so that the lock is never let go between the two."""
    real = path(root, UPGRADE_LOCK)
    os.makedirs(os.path.dirname(real), exist_ok=True)
    fd = _left_lock(real) if inherited else None
    if fd is None:
        fd = os.open(real, os.O_WRONLY | os.O_CREAT, 0o600)
    try:
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise Stop("an upgrade or another change is running: nothing was changed; try again when it is done")
        yield fd
    finally:
        os.close(fd)        # closing gives the lock back


def leave_lock(fd):
    """The program this process becomes by exec keeps the lock: see exclusive(inherited=True)."""
    os.set_inheritable(fd, True)
    os.environ[LOCK_ENV] = str(fd)


def _left_lock(real):
    """The descriptor named by leave_lock, where it is one of the lock file; else None. Programs started from here do
    not get it."""
    try:
        fd = int(os.environ.pop(LOCK_ENV, ""))
        if not os.path.samestat(os.fstat(fd), os.stat(real)):
            return None
        os.set_inheritable(fd, False)
    except (ValueError, OverflowError, OSError):
        return None
    return fd


def read_text(root, name, default=None):
    """The text of a file, or `default` when it is not there."""
    try:
        with open(path(root, name), encoding="utf-8", errors="surrogateescape") as f:
            return f.read()
    except FileNotFoundError:
        return default


def make_dir(root, name, mode):
    real = path(root, name)
    os.makedirs(real, exist_ok=True)
    os.chmod(real, mode)


def write_file(root, name, data, mode):
    """Writes `data` (str or bytes) through a temporary file and a rename, so a cut run never leaves half a file.
    Returns False, and touches nothing but the mode, when the file already holds exactly that."""
    real = path(root, name)
    if isinstance(data, str):
        data = data.encode("utf-8", "surrogateescape")
    try:
        with open(real, "rb") as f:
            if f.read() == data:
                os.chmod(real, mode)
                return False
    except FileNotFoundError:
        pass
    os.makedirs(os.path.dirname(real), exist_ok=True)
    temp = real + ".msb-tmp"
    if os.path.lexists(temp):
        os.unlink(temp)
    fd = os.open(temp, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(fd, "wb") as f:
        f.write(data)
        f.flush()
        os.fsync(f.fileno())
    os.chmod(temp, mode)
    os.replace(temp, real)
    return True


def remove_file(root, name):
    try:
        os.unlink(path(root, name))
    except FileNotFoundError:
        pass


class Manifest:
    """Every file, package, user, database and firewall rule the installer made (design 9.1), one JSON pair a line.
    record() is called before the thing is made: after a cut run the list may name something that is not there, never
    the other way round."""

    def __init__(self, file_path):
        self.path = file_path
        self.entries = []
        try:
            with open(file_path, encoding="utf-8") as f:
                for line in f:
                    if line.endswith("\n"):     # a half written last line was never acted on
                        kind, value = json.loads(line)
                        self.entries.append((kind, value))
        except FileNotFoundError:
            pass

    def record(self, kind, value=True):
        if (kind, value) in self.entries:
            return
        fd = os.open(self.path, os.O_WRONLY | os.O_CREAT | os.O_APPEND, 0o600)
        with os.fdopen(fd, "a", encoding="utf-8") as f:
            f.write(json.dumps([kind, value]) + "\n")
            f.flush()
            os.fsync(f.fileno())
        self.entries.append((kind, value))

    def has(self, kind, value=True):
        return (kind, value) in self.entries

    def values(self, kind):
        return [v for k, v in self.entries if k == kind]

    def forget(self, kind, value=True):
        """Takes an entry out again (a rolled back upgrade, a removed rule): the file is rewritten."""
        if (kind, value) not in self.entries:
            return
        self.entries = [e for e in self.entries if e != (kind, value)]
        text = "".join(json.dumps(list(e)) + "\n" for e in self.entries)
        write_file("/", os.path.abspath(self.path), text, 0o600)


@dataclasses.dataclass
class Answers:
    """The answers of the installer. install.conf holds them all except the administrator's password, the database
    administrator's login and the pasted files (which are files of their own)."""
    web_name: str = ""
    proxied: bool = False
    dongle_name: str = ""
    broker_port: int = 8883
    enrol_port: int = 8884
    cert_way: int = 1                  # 1: a certificate and key the person gives; 2: Let's Encrypt
    cert_pem: str = ""
    key_pem: str = ""
    le_email: str = ""
    cert_from: str = ""                # "site": the certificate the web server already had for the name
    proxy_ca: str = ""                 # PEM text of the CA file of authenticated origin pulls, or empty
    reply_text: str = "web"
    spare_key: str = ""                # base64 of the spare public key, or empty (design 7.3)
    mail: dict = None                  # host, port, security, user, password, sender; None while mail is not set up
    admin_user: str = ""
    admin_email: str = ""
    admin_password: str = ""
    db_admin: tuple = None             # (user, password) where the local root login is refused
    ssh_sources: list = dataclasses.field(default_factory=list)    # empty: SSH is left as it is
    from_value: str = ""               # the person's SSH_CONNECTION (design 10.1)
    add_ranges: list = dataclasses.field(default_factory=list)     # published ranges added beside a 443 allow that is there
    ssh_ports: list = dataclasses.field(default_factory=lambda: [22])
    proxy_ranges: list = dataclasses.field(default_factory=list)   # the published ranges, when proxied
    admin_hash: str = ""               # argon2id hash, in install.conf from step 1 until step 3
    firewall_approved: list = dataclasses.field(default_factory=list)  # the rule lines of the confirmed summary

    # Never written to install.conf: the administrator's password, the database login and the files.
    NOT_STORED = ("admin_password", "db_admin", "cert_pem", "key_pem", "proxy_ca", "proxy_ranges")


class InstallConf:
    """install.conf: the answers, mode 0600."""

    def __init__(self, file_path, values=None):
        self.path = file_path
        self.values = dict(values or {})

    @classmethod
    def load(cls, file_path):
        with open(file_path, encoding="utf-8") as f:
            return cls(file_path, json.load(f))

    def save(self):
        write_file("/", os.path.abspath(self.path), json.dumps(self.values, indent=1, sort_keys=True) + "\n", 0o600)

    @classmethod
    def from_answers(cls, file_path, answers):
        values = dataclasses.asdict(answers)
        for name in Answers.NOT_STORED:
            values.pop(name, None)
        return cls(file_path, values)

    def answers(self):
        """The stored answers as Answers; what is not stored is empty."""
        known = {f.name for f in dataclasses.fields(Answers)}
        return Answers(**{k: v for k, v in self.values.items() if k in known})


def load_answers(root):
    """Answers of an installed machine: install.conf, with the proxy ranges and the origin pull CA from their own
    files (without the CA, a configuration written again would let every client through)."""
    answers = InstallConf.load(path(root, INSTALL_CONF)).answers()
    ranges = read_text(root, PROXY_RANGES, "")
    answers.proxy_ranges = [line for line in ranges.split() if line]
    answers.proxy_ca = read_text(root, PROXY_CA, "")
    return answers
