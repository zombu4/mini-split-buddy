# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""A machine in a temporary folder for the installer's tests: a runner that records every command and answers it as a
small Ubuntu server would, and the files of fixtures/ laid out under the folder. openssl is run for real (it only
touches files under the folder); nothing else is started."""
import hashlib
import ipaddress
import os
import pathlib
import shutil
import tempfile

from msbsetup import common, mosquitto, questions

FIXTURES = pathlib.Path(__file__).resolve().parent / "fixtures"
RANGES4 = "198.51.100.0/24\n203.0.113.0/24\n"
RANGES6 = "2001:db8::/32\n"
RANGES = ["198.51.100.0/24", "203.0.113.0/24", "2001:db8::/32"]
SERVER_ADDRESS = "192.0.2.10"
PERSON = "192.0.2.77"
FROM = "%s 50000 %s 22" % (PERSON, SERVER_ADDRESS)
# The addresses of this fake machine and its names are from the documentation ranges, which stand for public addresses
# here; every other address the installer would ignore (loopback, private) it still ignores.
DOCUMENTATION = [ipaddress.ip_network(n) for n in ("192.0.2.0/24", "198.51.100.0/24", "203.0.113.0/24",
                                                   "2001:db8::/32")]
REAL_USABLE = questions.usable
questions.usable = lambda a: REAL_USABLE(a) or any(a.version == n.version and a in n for n in DOCUMENTATION)
# Commands that change the machine.
EFFECTS = ("apt-get", "useradd", "userdel", "systemctl", "chown", "certbot", "apparmor_parser")


def fixture(name):
    return (FIXTURES / name).read_text()


class FakeIO:
    """Answers by the start of the question; a list is used up one answer at a time."""

    def __init__(self, answers=None):
        self.answers = dict(answers or {})
        self.said, self.asked = [], []

    def say(self, text=""):
        self.said.append(text)

    # A refused answer is recorded like any other line, so tests read it with text().
    warn = good = bad = say

    def drop_typed(self):
        pass

    def entered(self):
        """The person presses Enter as soon as it is offered."""
        return True

    def _answer(self, prompt):
        self.asked.append(prompt)
        for start, value in self.answers.items():
            if prompt.startswith(start):
                if isinstance(value, list):
                    if not value:
                        raise AssertionError("asked too often: %s" % prompt)
                    return value.pop(0)
                return value
        raise AssertionError("an unexpected question: %s" % prompt)

    ask = _answer
    secret = _answer

    def block(self, prompt, hidden=False):
        return self._answer(prompt)

    def text(self):
        return "\n".join(self.said)


class FakeMosquitto:
    """msbsetup.mosquitto with the calls that need a running broker replaced."""
    Paths = mosquitto.Paths
    APP_CLIENT_ID = mosquitto.APP_CLIENT_ID
    render_conf = staticmethod(mosquitto.render_conf)
    render_dropin = staticmethod(mosquitto.render_dropin)

    def __init__(self):
        self.calls = []
        self.refusals = []

    def find_plugin(self, root="/"):
        return os.path.join(root, "usr/lib/x86_64-linux-gnu/mosquitto_dynamic_security.so")

    def init_dynsec(self, path, web_password):
        self.calls.append("init_dynsec")
        with open(path, "w") as f:
            f.write("{}")

    binding = None   # the client id the web app's login is bound to

    def bind_web_client(self, path, client_id):
        self.calls.append(("bind", client_id))
        previous, self.binding = self.binding, client_id
        return previous

    def check_refusals(self, host, port, ca, web_password=None, web_port=1883):
        self.calls.append("check_refusals")
        return list(self.refusals)


class FakeMachine(common.Runner):
    def __init__(self):
        self.root = tempfile.mkdtemp(prefix="msb-test-")
        self.calls = []                  # (argv tuple, input, env)
        self.packages = {"ufw", "openssl", "curl"}
        self.users = {"root"}
        self.rules = []                  # lines "ufw allow ..."
        self.active = False
        self.ssh_port = 22
        self.listening = ["tcp LISTEN 0 4096 0.0.0.0:22 0.0.0.0:*", "tcp LISTEN 0 4096 [::]:22 [::]:*",
                          "udp UNCONN 0 0 127.0.0.53%lo:53 0.0.0.0:*"]
        self.established = ["0 0 %s:22 %s:50000" % (SERVER_ADDRESS, PERSON)]
        self.names = {"web.example.org": [SERVER_ADDRESS], "dongle.example.org": [SERVER_ADDRESS]}
        self.outside = {}
        self.databases = ["information_schema", "mysql", "performance_schema", "sys"]
        self.db_users = ["root", "mysql", "mariadb.sys"]
        self.refuse_root_login = False
        self.schema = 0
        self.admins = 0
        self.push_keys = 0
        self.sql = []
        self.fail = {}                   # start of argv (tuple) -> Result to give instead
        self.nft = "table ip filter\ntable ip6 filter\n"
        self.pages = {}                  # curl URL -> (headers, body)
        self.lookup_failures = {}        # (name, "A" or "AAAA") -> what resolvectl says when it cannot look
        self.ranges = (RANGES4, RANGES6)
        self.apt_policy = "mariadb-server:\n  500 http://archive.ubuntu.com/ubuntu resolute/main amd64 Packages\n"
        self.journal = ""                # what journalctl -u ssh holds
        self.sshd_effective = {"pubkeyauthentication": "yes", "authenticationmethods": "any",
                               "authorizedkeysfile": ".ssh/authorized_keys .ssh/authorized_keys2"}
        self.sshd_earlier = {}           # options an earlier line of sshd's configuration fixes
        self.put("/etc/os-release", 'ID=ubuntu\nVERSION_ID="26.04"\n')
        self.put("/etc/default/ufw", 'IPV6=yes\nDEFAULT_INPUT_POLICY="ACCEPT"\n')
        self.put(common.BEFORE_RULES, fixture("before.rules"))
        self.put(common.BEFORE6_RULES, fixture("before6.rules"))
        self.put("/var/www/html/index.nginx-debian.html", "welcome\n")

    def close(self):
        shutil.rmtree(self.root)

    # -- the file system --------------------------------------------------------------------------------------------

    def path(self, name):
        return common.path(self.root, name)

    def put(self, name, text):
        real = self.path(name)
        os.makedirs(os.path.dirname(real), exist_ok=True)
        with open(real, "w") as f:
            f.write(text)

    def get(self, name):
        with open(self.path(name)) as f:
            return f.read()

    def link(self, name, target):
        os.makedirs(os.path.dirname(self.path(name)), exist_ok=True)
        os.symlink(target, self.path(name))

    def tree(self):
        """Every file and link under the root with its contents, to see that nothing changed."""
        found = {}
        for folder, folders, files in os.walk(self.root):
            for name in files + [d for d in folders if os.path.islink(os.path.join(folder, d))]:
                full = os.path.join(folder, name)
                if os.path.islink(full):
                    found[full] = "-> " + os.readlink(full)
                else:
                    with open(full, "rb") as f:
                        found[full] = f.read()
        return found

    # -- shapes of a server ---------------------------------------------------------------------------------------

    def stock_nginx(self):
        self.packages |= {"nginx", "nginx-common"}
        self.put("/etc/nginx/nginx.conf", fixture("nginx-main.conf"))
        self.put("/etc/nginx/sites-available/default", fixture("nginx-stock-default"))
        self.link("/etc/nginx/sites-enabled/default", "/etc/nginx/sites-available/default")
        self.listening += ["tcp LISTEN 0 511 0.0.0.0:80 0.0.0.0:*"]

    def quiet_nginx(self):
        """All four quiet parts, headers-more, a proxied holding site and its rules."""
        self.packages |= {"nginx", "nginx-common", "libnginx-mod-http-headers-more-filter"}
        self.put("/etc/nginx/nginx.conf", fixture("nginx-main.conf"))
        self.put("/etc/nginx/sites-available/default", fixture("nginx-quiet-default"))
        self.put("/etc/nginx/sites-available/holding", fixture("nginx-holding-site"))
        self.link("/etc/nginx/sites-enabled/default", "/etc/nginx/sites-available/default")
        self.link("/etc/nginx/sites-enabled/holding", "/etc/nginx/sites-available/holding")
        self.put("/etc/nginx/conf.d/00-quiet.conf", fixture("nginx-quiet-reply.conf"))
        self.put("/etc/nginx/conf.d/10-realip.conf", fixture("nginx-realip.conf"))
        self.link("/etc/nginx/modules-enabled/50-headers-more.conf",
                  "/usr/share/nginx/modules-available/mod-http-headers-more-filter.conf")
        self.put("/var/www/holding/e.html", "\n")
        self.rules = [line for line in fixture("ufw-added-proxied.txt").splitlines() if line.startswith("ufw ")]
        self.active = True
        self.put("/etc/default/ufw", 'IPV6=yes\nDEFAULT_INPUT_POLICY="DROP"\n')
        self.listening += ["tcp LISTEN 0 511 0.0.0.0:80 0.0.0.0:*", "tcp LISTEN 0 511 0.0.0.0:443 0.0.0.0:*"]
        self.names = {"web.example.org": ["198.51.100.20"], "dongle.example.org": [SERVER_ADDRESS]}

    # -- commands -----------------------------------------------------------------------------------------------------

    def effects(self):
        """The commands that changed, or would have changed, the machine."""
        found = []
        for argv, stdin, _ in self.calls:
            words = " ".join(argv)
            if argv[0] in EFFECTS or (argv[0] == "ufw" and argv[1] not in ("show", "status")):
                found.append(words)
            elif argv[0] == "mariadb" and any(w in (stdin or words).upper()
                                              for w in ("CREATE ", "DROP ", "INSERT ", "GRANT ")):
                found.append(words)
        return found

    def ran(self, *start):
        return [list(argv) for argv, _, _ in self.calls if argv[:len(start)] == start]

    def run(self, argv, input=None, env=None):
        argv = [str(a) for a in argv]
        self.calls.append((tuple(argv), input, env))
        for start, result in self.fail.items():
            if tuple(argv[:len(start)]) == start:
                return result
        if argv[0] in ("openssl", "ssh-keygen"):
            return common.Runner.run(self, argv, input=input, env=env)
        handler = getattr(self, "do_" + os.path.basename(argv[0]).replace("-", "_"), None)
        if handler is None:
            return common.Result(127, "", argv[0] + ": not found")
        return handler(argv, input)

    def do_dpkg_query(self, argv, stdin):
        if argv[-1] == "nginx-common" and "Conffiles" in argv[-2]:
            stock = hashlib.md5(fixture("nginx-stock-default").encode()).hexdigest()
            return common.Result(0, " /etc/nginx/sites-available/default %s\n" % stock)
        if argv[-1] in self.packages:
            return common.Result(0, "ii ")
        return common.Result(1, "", "no packages found")

    def do_apt_get(self, argv, stdin):
        if argv[1] == "install":
            self.packages |= {w for w in argv[2:] if not w.startswith("-")}
        return common.Result()

    def do_apparmor_parser(self, argv, stdin):
        """Loading a profile again: it succeeds when the profile file is there, as on Ubuntu."""
        return common.Result(0 if os.path.exists(self.path(argv[-1])) else 1)

    def do_sshd(self, argv, stdin):
        if "-t" in argv:
            return common.Result()
        if "-C" not in argv:
            return common.Result(0, "port %d\nlistenaddress 0.0.0.0:%d\n" % (self.ssh_port, self.ssh_port))
        passwords = "no" if os.path.exists(self.path("/etc/ssh/sshd_config.d/00-msb.conf")) else "yes"
        found = dict(self.sshd_effective, passwordauthentication=passwords, kbdinteractiveauthentication=passwords,
                     x11forwarding=passwords)
        found.update(self.sshd_earlier)
        return common.Result(0, "".join("%s %s\n" % item for item in found.items()))

    def do_journalctl(self, argv, stdin):
        return common.Result(0, self.journal)

    def do_apt_cache(self, argv, stdin):
        return common.Result(0, self.apt_policy)

    def do_ss(self, argv, stdin):
        lines = self.established if "established" in argv else self.listening
        return common.Result(0, "".join(line + "\n" for line in lines))

    def do_getent(self, argv, stdin):
        if argv[1] != "passwd" or argv[2] not in self.users:
            return common.Result(2)
        return common.Result(0, "%s:x:%d:%d::/home/%s:/bin/bash\n" % (argv[2], os.getuid(), os.getgid(), argv[2]))

    def do_resolvectl(self, argv, stdin):
        if argv[1] == "flush-caches":
            return common.Result()
        kind, name = argv[-2].split("=", 1)[1], argv[-1]
        if (name, kind) in self.lookup_failures:
            return common.Result(1, "", "%s: resolve call failed: %s" % (name, self.lookup_failures[name, kind]))
        found = self.names.get(name)
        if not found:
            return common.Result(1, "", "%s: resolve call failed: Name '%s' not found" % (name, name))
        records = [a for a in found if (":" in a) == (kind == "AAAA")]
        if not records:
            return common.Result(1, "", "%s: resolve call failed: '%s' does not have any RR of the requested type"
                                 % (name, name))
        return common.Result(0, "".join("%s IN %s %-20s -- link: eth0\n" % (name, kind, a) for a in records))

    def do_ip(self, argv, stdin):
        return common.Result(0, "2: eth0    inet %s/24 brd 192.0.2.255 scope global eth0\n" % SERVER_ADDRESS)

    def do_ufw(self, argv, stdin):
        if argv[1:] == ["show", "added"]:
            body = "".join(rule + "\n" for rule in self.rules) or "(None)\n"
            return common.Result(0, "Added user rules (see 'ufw status' for running firewall):\n" + body)
        if argv[1:] == ["status"]:
            return common.Result(0, "Status: %s\n" % ("active" if self.active else "inactive"))
        if argv[1] == "allow":
            line = " ".join(argv)
            if line not in [r.split(" comment ")[0] for r in self.rules]:
                self.rules.append(line)
        elif argv[1] == "delete":
            gone = " ".join(["ufw"] + argv[2:])
            self.rules = [r for r in self.rules if r.split(" comment ")[0] != gone]
        elif argv[1] == "default":
            self.put("/etc/default/ufw", 'IPV6=yes\nDEFAULT_INPUT_POLICY="DROP"\n')
        elif argv[1:] == ["--force", "enable"]:
            self.active = True
        return common.Result()

    def do_iptables(self, argv, stdin, name=None):
        name = name or common.BEFORE_RULES
        lines = [line for line in self.get(name).splitlines() if line.startswith("-A %s " % argv[2])]
        return common.Result(0, "".join(line + "\n" for line in lines))

    def do_ip6tables(self, argv, stdin):
        return self.do_iptables(argv, stdin, common.BEFORE6_RULES)

    def do_iptables_save(self, argv, stdin):
        return common.Result(0, fixture("iptables-save.txt") if self.active else "")

    def do_ip6tables_save(self, argv, stdin):
        return common.Result(0, fixture("ip6tables-save.txt") if self.active else "")

    def do_nft(self, argv, stdin):
        return common.Result(0, self.nft if self.active else "")

    def do_nginx(self, argv, stdin):
        if argv[1] != "-T":
            return common.Result()
        text = []
        names = [common.NGINX_CONF]
        main = common.read_text(self.root, common.NGINX_CONF, "")
        for folder in ("/etc/nginx/modules-enabled", "/etc/nginx/conf.d", "/etc/nginx/sites-enabled"):
            if "include " + folder + "/" in main and os.path.isdir(self.path(folder)):
                names += [folder + "/" + n for n in sorted(os.listdir(self.path(folder)))]
        for name in names:
            real = self.path(name)
            if os.path.islink(real):
                real = self.path(os.readlink(real))
            body = ""
            if os.path.isfile(real):
                with open(real) as f:
                    body = f.read()
            text.append("# configuration file %s:\n%s\n" % (name, body))
        return common.Result(0, "".join(text))

    def do_mariadb(self, argv, stdin):
        login = any(a.startswith("--user=") for a in argv)
        if self.refuse_root_login and not login:
            return common.Result(1, "", "Access denied")
        sql = stdin if stdin is not None else argv[argv.index("-e") + 1]
        self.sql.append(sql)
        out = ""
        if sql.startswith("SHOW DATABASES"):
            out = "\n".join(self.databases)
        elif "global_priv" in sql:
            out = "\n".join(self.db_users)
        elif sql.startswith("SHOW TABLES"):
            out = "schema_version\n" if self.schema else ""
        elif "MAX(version)" in sql:
            out = "%d\t%d" % (self.schema, self.schema)
        elif "COUNT(*) FROM settings WHERE name = 'vapid_key'" in sql:
            out = str(self.push_keys)
        elif "VALUES ('vapid_key'" in sql:
            self.push_keys = 1
        elif "COUNT(*) FROM accounts" in sql:
            out = str(self.admins)
        elif "SELECT email FROM accounts" in sql:
            out = "admin@example.org\n"
        elif sql.startswith("INSERT INTO accounts"):
            self.admins += 1
        elif sql.startswith("DROP DATABASE"):
            self.schema = self.admins = 0
        elif "INSERT INTO schema_version" in sql:
            self.schema = max(self.schema, int(sql.rsplit("VALUES (", 1)[1].split(",")[0]))
        elif sql.startswith("-- dump"):
            self.schema, self.admins = 1, 1
        return common.Result(0, out + ("\n" if out else ""))

    def do_mariadb_dump(self, argv, stdin):
        target = [a for a in argv if a.startswith("--result-file=")][0].split("=", 1)[1]
        with open(target, "w") as f:
            f.write("-- dump of msb\n")
        return common.Result()

    def do_curl(self, argv, stdin):
        url = argv[-1]
        if url in ("https://www.cloudflare.com/ips-v4", "https://www.cloudflare.com/ips-v6"):
            return common.Result(0, self.ranges[0] if url.endswith("v4") else self.ranges[1])
        if "ipify" in url:
            version = 6 if "api6" in url else 4
            if version in self.outside:
                return common.Result(0, self.outside[version])
            return common.Result(28, "", "timed out")
        if url in self.pages:
            head, body = self.pages[url]
            if "-o" in argv:
                with open(argv[argv.index("-o") + 1], "w") as f:
                    f.write(body)
                return common.Result()
            return common.Result(0, head + "\r\n\r\n" + body if "-D" in argv else body)
        if url.endswith("/api/v1/health"):
            return common.Result(0, '{"ok": true, "ready": true}')
        return common.Result(52, "", "Empty reply from server")

    def do_python3(self, argv, stdin):
        if "new_private_key" in argv[-2]:
            return common.Result(0, "K" * 43)
        return common.Result(0, "$argon2id$test$" + hashlib.sha256(stdin.encode()).hexdigest())

    def do_useradd(self, argv, stdin):
        self.users.add(argv[-1])
        return common.Result()

    def do_systemctl(self, argv, stdin):
        return common.Result()

    def do_chown(self, argv, stdin):
        return common.Result()

    def do_certbot(self, argv, stdin):
        return common.Result()

    def do_userdel(self, argv, stdin):
        self.users.discard(argv[-1])
        return common.Result()

    def do_msb_ssh_limit(self, argv, stdin):
        return common.Result(0, "SSH is now allowed from: %s\n" % ", ".join(argv[3:]))


def make_pair(folder, name="web.example.org", days=90, passphrase=None):
    """A self signed certificate and its key made by openssl, as PEM texts."""
    crt, key = os.path.join(folder, "c.pem"), os.path.join(folder, "k.pem")
    argv = ["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-days", str(days),
            "-subj", "/CN=test", "-addext", "subjectAltName=DNS:" + name, "-keyout", key, "-out", crt]
    argv += ["-passout", "pass:" + passphrase] if passphrase else ["-nodes"]
    common.Runner().check(argv)
    with open(crt) as f, open(key) as g:
        return f.read(), g.read()


def public_line(folder):
    """The base64 of a fresh P-256 public key: a spare line."""
    key = os.path.join(folder, "spare.pem")
    common.Runner().check(["openssl", "genpkey", "-algorithm", "EC", "-pkeyopt", "ec_paramgen_curve:P-256", "-out", key])
    pem = common.Runner().check(["openssl", "pkey", "-in", key, "-pubout"]).out
    return "".join(pem.split("\n")[1:-2])


def answers(**changes):
    """The answers of a proxied install like a real one, with example names."""
    a = common.Answers(web_name="web.example.org", proxied=True, dongle_name="dongle.example.org",
                       cert_way=1, reply_text="example reply", admin_user="boss", admin_email="boss@example.org",
                       admin_password="correct horse battery", proxy_ranges=list(RANGES), from_value=FROM)
    for name, value in changes.items():
        setattr(a, name, value)
    return a


def package(folder, version="1.0.0"):
    """A release folder as tools/pack_server.py lays it out, from the tree."""
    server = FIXTURES.parent.parent
    target = os.path.join(folder, "package-" + version)
    for part in ("setup", "schema", "web", "app"):
        shutil.copytree(server / part, os.path.join(target, part), ignore=shutil.ignore_patterns("__pycache__"))
    with open(os.path.join(target, "VERSION"), "w") as f:
        f.write(version + "\n")
    return target


class Installed:
    """A finished install on a fake machine shaped like a real one."""

    def __init__(self, test, **changes):
        from msbsetup import maintain, steps
        self.machine = FakeMachine()
        test.addCleanup(self.machine.close)
        folder = tempfile.TemporaryDirectory()
        test.addCleanup(folder.cleanup)
        self.folder = folder.name
        self.package = package(self.folder)
        self.cert, self.key = make_pair(self.folder)
        self.broker = FakeMosquitto()
        self.machine.quiet_nginx()
        self.machine.listening += ["tcp LISTEN 0 511 0.0.0.0:8883 0.0.0.0:*", "tcp LISTEN 0 511 0.0.0.0:8884 0.0.0.0:*"]
        changes.setdefault("cert_pem", self.cert)
        changes.setdefault("key_pem", self.key)
        steps.run(answers(**changes), self.machine, root=self.machine.root, package=self.package,
                  broker_setup=self.broker)
        self.machine.calls.clear()
        self._maintain = maintain

    def run(self, answers=None):
        """A steps.Run as a maintenance program has it."""
        io = FakeIO(answers)
        return self._maintain.installed_run(runner=self.machine, root=self.machine.root, io=io, package=self.package,
                                            broker_setup=self.broker)
