# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# The clean server check (design 10.2): run by every first install and restore before any question and any change.
# Nothing here changes the machine. There is no switch to skip it.
#
# A server passes when it is fresh, or when what is on it is the "quiet" nginx setup the design names: nothing answers
# unknown names, the server does not say what it is, and at most one holding site waits for the gateway.
import dataclasses
import hashlib
import ipaddress
import os
import re

from . import common, firewall

SYSTEM_DATABASES = {"information_schema", "mysql", "performance_schema", "sys"}
SYSTEM_USERS = {"root", "mysql", "mariadb.sys"}
CONTAINER_PACKAGES = ("docker.io", "docker-ce", "docker-ce-cli", "containerd", "containerd.io", "podman")
BUILTIN_CHAINS = {"INPUT", "OUTPUT", "FORWARD", "PREROUTING", "POSTROUTING"}
NGINX_DIR = "/etc/nginx"


@dataclasses.dataclass
class Site:
    """The holding site of design 10.2: the name it answers, its certificate and key, the folder of its page."""
    file: str
    server_name: str
    cert: str
    key: str
    folder: str


@dataclasses.dataclass
class Survey:
    """What the check found: the failed lines, and what the questions need to know about the machine."""
    failed: list = dataclasses.field(default_factory=list)
    ssh_ports: list = dataclasses.field(default_factory=lambda: [22])
    rules: list = dataclasses.field(default_factory=list)
    ufw_active: bool = False
    nginx: bool = False              # nginx is installed
    mariadb: bool = False            # MariaDB is installed
    db_needs_login: bool = False     # the local root login was refused; line 5 is checked once a login is given
    quiet_reply: str = None          # the Server text of an accepted quiet file
    site: Site = None


def installed(runner, package):
    result = runner.run(["dpkg-query", "-W", "-f", "${db:Status-Abbrev}", package])
    return result.ok and result.out.startswith("ii")


# ---- nginx --------------------------------------------------------------------------------------------------------

_TOKEN = re.compile(r'\s+|#[^\n]*|"((?:\\.|[^"\\])*)"|\'((?:\\.|[^\'\\])*)\'|([{};])|([^\s{};"\'#][^\s{};]*)')


def parse_nginx(text):
    """nginx configuration as a list of (words, children) pairs; children is None for a plain directive. Comments and
    white space are gone. ValueError for text that does not parse."""
    stack, words, position = [[]], [], 0
    while position < len(text):
        found = _TOKEN.match(text, position)
        if not found:
            raise ValueError("unreadable at byte %d" % position)
        position = found.end()
        double, single, mark, word = found.groups()
        if double is not None or single is not None:
            words.append(double if double is not None else single)
        elif word is not None:
            words.append(word)
        elif mark == ";":
            if words:
                stack[-1].append((tuple(words), None))
            words = []
        elif mark == "{":
            children = []
            stack[-1].append((tuple(words), children))
            stack.append(children)
            words = []
        elif mark == "}":
            if len(stack) == 1 or words:
                raise ValueError("a '}' out of place")
            stack.pop()
    if len(stack) != 1 or words:
        raise ValueError("the text ends inside a block or a directive")
    return stack[0]


def _directives(tree):
    """The plain directives of a level as sorted words; None when the level holds a block."""
    if any(children is not None for _, children in tree):
        return None
    return sorted(words for words, _ in tree)


def quiet_default(tree):
    """The quiet `default` site: 444 on port 80, no handshake for an unknown name on 443."""
    if len(tree) != 2 or any(words != ("server",) or children is None for words, children in tree):
        return False
    wanted = [
        sorted([("listen", "80", "default_server"), ("listen", "[::]:80", "default_server"), ("return", "444")]),
        sorted([("listen", "443", "ssl", "default_server"), ("listen", "[::]:443", "ssl", "default_server"),
                ("ssl_reject_handshake", "on")]),
    ]
    found = []
    for _, children in tree:
        lines = _directives(children)
        if lines is None:
            return False
        found.append([line for line in lines if line != ("server_name", "_")])
        if len(lines) - len(found[-1]) > 1:
            return False
    return sorted(found) == sorted(wanted)


def quiet_reply(tree):
    """The quiet conf.d file of headers-more: returns the Server text, or None when the file is something else."""
    lines = _directives(tree)
    if lines is None:
        return None
    text = None
    for line in lines:
        if line[0] == "more_set_headers" and len(line) == 2 and line[1].startswith("Server: ") and text is None:
            text = line[1][len("Server: "):]
        elif line not in (("etag", "off"), ("server_tokens", "off")):
            return None
    return text


def real_ip_file(tree):
    """The quiet conf.d file of the proxy's ranges."""
    lines = _directives(tree)
    if not lines:
        return False
    headers = ranges = 0
    for line in lines:
        if len(line) != 2:
            return False
        if line[0] == "real_ip_header":
            headers += 1
        elif line[0] == "set_real_ip_from":
            try:
                net = ipaddress.ip_network(line[1])
            except ValueError:
                return False
            if net.prefixlen < (8 if net.version == 4 else 16):
                return False
            ranges += 1
        else:
            return False
    return headers == 1 and ranges > 0


def parse_site(tree, name):
    """The holding site: one server on 443 for one name that only answers 404 with a tiny page. None else."""
    if len(tree) != 1 or tree[0][0] != ("server",) or tree[0][1] is None:
        return None
    plain, blocks = [], {}
    for words, children in tree[0][1]:
        if children is None:
            plain.append(words)
        elif words in blocks:
            return None
        else:
            blocks[words] = _directives(children)
    one = {}
    listens = []
    for words in plain:
        if words[0] == "listen":
            listens.append(words)
        elif words[0] in one:
            return None
        else:
            one[words[0]] = words[1:]
    if sorted(listens) != sorted([("listen", "443", "ssl"), ("listen", "[::]:443", "ssl")]):
        return None
    allowed = {"server_name", "ssl_certificate", "ssl_certificate_key", "ssl_protocols", "error_page"}
    if set(one) - allowed or not {"server_name", "ssl_certificate", "ssl_certificate_key", "error_page"} <= set(one):
        return None
    if any(len(one[k]) != 1 for k in ("server_name", "ssl_certificate", "ssl_certificate_key")):
        return None
    page = one["error_page"][-1]
    codes = one["error_page"][:-1]
    if not codes or not all(c.isdigit() for c in codes) or not page.startswith("/"):
        return None
    if set(blocks) != {("location", "=", page), ("location", "/")}:
        return None
    if blocks[("location", "/")] != [("return", "404")]:
        return None
    inner = blocks[("location", "=", page)]
    if inner is None or len(inner) != 2 or inner[0] != ("internal",) or inner[1][0] != "root" or len(inner[1]) != 2:
        return None
    folder = os.path.normpath(inner[1][1])
    return Site(name, one["server_name"][0], one["ssl_certificate"][0], one["ssl_certificate_key"][0], folder)


def _resolve(root, name):
    """Follows the links of a machine path without leaving `root`."""
    for _ in range(8):
        real = common.path(root, name)
        if not os.path.islink(real):
            break
        target = os.readlink(real)
        name = target if os.path.isabs(target) else os.path.normpath(os.path.join(os.path.dirname(name), target))
    return name


def _listing(root, name):
    try:
        return sorted(os.listdir(common.path(root, name)))
    except FileNotFoundError:
        return []


def _stock_default_sum(runner):
    result = runner.run(["dpkg-query", "-W", "-f", "${Conffiles}\n", "nginx-common"])
    for line in result.out.splitlines():
        words = line.split()
        if len(words) >= 2 and words[0] == NGINX_DIR + "/sites-available/default":
            return words[1]
    return None


def _holding_folder_ok(root, folder):
    if os.path.dirname(folder) != "/var/www":
        return False
    names = _listing(root, folder)
    if len(names) != 1:
        return False
    real = common.path(root, folder + "/" + names[0])
    return os.path.isfile(real) and not os.path.islink(real) and os.path.getsize(real) <= 64


def nginx_state(runner, root):
    """Line 4: (failed lines, quiet Server text or None, holding site or None)."""
    failed, reply, site = [], None, None
    stock_sum = _stock_default_sum(runner)
    sites, confs = _listing(root, NGINX_DIR + "/sites-enabled"), _listing(root, NGINX_DIR + "/conf.d")
    stock = False
    found = {}
    accepted = set()
    for folder, names in (("sites-enabled", sites), ("conf.d", confs)):
        for name in names:
            where = "%s/%s/%s" % (NGINX_DIR, folder, name)
            text = common.read_text(root, _resolve(root, where))
            if text is None:
                failed.append("line 4: %s cannot be read" % where)
                continue
            if folder == "sites-enabled" and name == "default" and stock_sum == hashlib.md5(
                    text.encode("utf-8", "surrogateescape")).hexdigest():
                stock = True
                accepted.add(where)
                continue
            try:
                tree = parse_nginx(text)
            except ValueError:
                failed.append("line 4: %s does not parse" % where)
                continue
            kind = None
            if folder == "sites-enabled":
                if quiet_default(tree):
                    kind = "default"
                else:
                    holding = parse_site(tree, where)
                    if holding and _holding_folder_ok(root, holding.folder):
                        kind, site = "site", holding
            else:
                text_of = quiet_reply(tree)
                if text_of is not None:
                    kind, reply = "reply", text_of
                elif real_ip_file(tree):
                    kind = "realip"
            if kind is None:
                failed.append("line 4: %s is not part of a stock or a quiet nginx" % where)
            elif kind in found:
                failed.append("line 4: %s and %s are two files of one kind" % (found[kind], where))
            else:
                found[kind] = where
                accepted.add(where)
    if stock and (found or confs):
        failed.append("line 4: the package's default site stands beside other configuration")
    for name in _listing(root, NGINX_DIR + "/modules-enabled"):
        where = "%s/modules-enabled/%s" % (NGINX_DIR, name)
        real = common.path(root, where)
        if not (os.path.islink(real) and os.readlink(real).startswith("/usr/share/nginx/modules-available/")):
            failed.append("line 4: %s is not a link to a packaged module" % where)
    dump = runner.run(["nginx", "-T"])
    if not dump.ok:
        failed.append("line 4: 'nginx -T' fails, so the configuration cannot be checked")
    else:
        failed += _other_blocks(dump.out, accepted)
    return failed, reply, site


def _other_blocks(dump, accepted):
    """No `server` and no `stream` block anywhere outside the accepted files."""
    failed = []
    parts = re.split(r"(?m)^# configuration file (.+):$", dump)
    for name, text in zip(parts[1::2], parts[2::2]):
        if name in accepted:
            continue
        try:
            todo = list(parse_nginx(text))
        except ValueError:
            failed.append("line 4: %s does not parse" % name)
            continue
        while todo:
            words, children = todo.pop()
            if children is not None:
                if words[:1] in (("server",), ("stream",)):
                    failed.append("line 4: %s holds a '%s' block" % (name, words[0]))
                todo += children
    return failed


def holding_site(runner, root="/"):
    """The holding site of an accepted nginx, or None."""
    return nginx_state(runner, root)[2]


# ---- the other lines ------------------------------------------------------------------------------------------------

def check_os(root):
    values = {}
    for line in (common.read_text(root, "/etc/os-release", "")).splitlines():
        key, equals, value = line.partition("=")
        if equals:
            values[key] = value.strip().strip('"')
    if values.get("ID") != "ubuntu" or values.get("VERSION_ID") != "26.04":
        return ["line 1: this is not Ubuntu 26.04"]
    return []


def ssh_ports(runner):
    result = runner.run(["sshd", "-T"])
    ports = []
    for line in result.out.splitlines():
        words = line.split()
        if len(words) == 2 and words[0] == "port" and words[1].isdigit():
            ports.append(int(words[1]))
    return ports if result.ok else []


def listeners(runner):
    """(protocol, address, port) of every socket that listens."""
    found = []
    for line in runner.check(["ss", "-H", "-lntu"]).out.splitlines():
        words = line.split()
        if len(words) < 5:
            continue
        address, _, port = words[4].rpartition(":")
        address = address.strip("[]").split("%")[0].strip("[]")
        found.append((words[0], address, int(port)))
    return found


def is_loopback(address):
    if address == "*":
        return False
    ip = ipaddress.ip_address(address)
    mapped = getattr(ip, "ipv4_mapped", None)
    return (mapped or ip).is_loopback


# The ends of line 2 for a port the dongles are to have; each has its own remedy.
TAKEN = ", a port the dongles need"
TAKEN_LOCAL = ", a port the dongles need, for this machine only"
DONGLE_PORTS = (8883, 8884)


def check_taken(runner, ports):
    """Line 2 for programs that listen on loopback only, on a dongle port: they are allowed anywhere else, but the
    gateway cannot have the port while they hold it."""
    return ["line 2: something listens on TCP port %d (%s)%s" % (port, address, TAKEN_LOCAL)
            for protocol, address, port in listeners(runner)
            if protocol == "tcp" and port in ports and is_loopback(address)]


def check_listening(runner, ports_ssh, web_allowed, dongle_ports=DONGLE_PORTS):
    failed = check_taken(runner, dongle_ports)
    allowed = set(ports_ssh) | ({80, 443} if web_allowed else set())
    for protocol, address, port in listeners(runner):
        if is_loopback(address):
            continue
        if protocol == "tcp" and port in allowed:
            continue
        if protocol == "udp" and port in (68, 546):     # the DHCP client
            continue
        taken = TAKEN if protocol == "tcp" and port in dongle_ports else ""
        failed.append("line 2: something listens on %s port %d (%s)%s" % (protocol.upper(), port, address, taken))
    return failed


def check_packages(runner, root):
    failed = []
    if installed(runner, "mosquitto"):
        failed.append("line 3: the mosquitto package is installed")
    if os.path.lexists(common.path(root, common.MOSQUITTO_DIR)):
        failed.append("line 3: /etc/mosquitto/ exists")
    failed += ["line 3: the package %s is installed" % p for p in CONTAINER_PACKAGES if installed(runner, p)]
    return failed


def check_database(runner, login=None):
    """Line 5. None when the server refuses the login (the questions then ask for one)."""
    argv = ["mariadb", "--batch", "--skip-column-names", "--protocol=socket"]
    env = None
    if login:
        argv.append("--user=" + login[0])
        env = {"MYSQL_PWD": login[1]}
    databases = runner.run(argv + ["-e", "SHOW DATABASES"], env=env)
    users = runner.run(argv + ["-e", "SELECT User FROM mysql.global_priv"], env=env)
    if not databases.ok or not users.ok:
        return None
    failed = ["line 5: MariaDB holds the database %s" % d
              for d in databases.out.split("\n") if d and d not in SYSTEM_DATABASES]
    failed += ["line 5: MariaDB has the user %s" % u
               for u in sorted(set(users.out.split("\n"))) if u and u not in SYSTEM_USERS]
    return failed


def check_certbot(root):
    failed = ["line 6: certbot has the renewal file %s" % n for n in _listing(root, "/etc/letsencrypt/renewal")]
    for name in _listing(root, "/etc/letsencrypt/live"):
        if os.path.isdir(common.path(root, "/etc/letsencrypt/live/" + name)):
            failed.append("line 6: certbot holds a certificate for %s" % name)
    return failed


def check_www(root, site):
    allowed = {"html"}
    if site:
        allowed.add(os.path.basename(site.folder))
    return ["line 7: /var/www/%s is there" % n for n in _listing(root, "/var/www") if n not in allowed]


def _chains(runner, command, family):
    """Line 8 for one iptables-save: (failed lines, names of its tables)."""
    result = runner.run([command])
    if result.code == 127:
        return [], []
    if not result.ok:
        return ["line 8: %s fails" % command], []
    failed, tables, table = [], [], ""
    for line in result.out.splitlines():
        if line.startswith("*"):
            table = line[1:].strip()
            tables.append("table %s %s" % (family, table))
        elif line.startswith(":"):
            name = line[1:].split()[0]
            if name not in BUILTIN_CHAINS and not name.startswith("ufw"):
                failed.append("line 8: %s has the chain %s, which is not ufw's" % (command, name))
        elif line.startswith("-A "):
            words = line.split()
            if words[1] in BUILTIN_CHAINS:
                target = words[words.index("-j") + 1] if "-j" in words else ""
                if not target.startswith("ufw"):
                    failed.append("line 8: %s has a rule beside ufw: %s" % (command, line))
    return failed, tables


def check_firewall(runner, rules, ports_ssh):
    failed = []
    allowed = set(ports_ssh) | {80, 443}
    for rule in rules:
        if not rule.simple or rule.proto not in ("", "tcp") or not rule.ports or not set(rule.ports) <= allowed:
            failed.append("line 8: the firewall rule '%s' is not an allow of SSH, 80 or 443" % rule.raw)
    known = []
    for command, family in (("iptables-save", "ip"), ("ip6tables-save", "ip6")):
        more, tables = _chains(runner, command, family)
        failed += more
        known += tables
    nft = runner.run(["nft", "list", "tables"])
    if nft.ok:
        failed += ["line 8: nftables has '%s', which iptables does not report" % line.strip()
                   for line in nft.out.splitlines() if line.strip() and line.strip() not in known]
    return failed


# What to do about a failed line, by its number.
REMEDIES = {
    1: "Use a fresh Ubuntu 26.04 server.",
    2: "Stop and remove that program; the gateway needs a server that does nothing else.",
    3: "Remove it: 'sudo apt-get purge <package>' (and 'sudo rm -r /etc/mosquitto' where that folder is left).",
    4: "Take that nginx file or block away, or use a fresh server.",
    5: "Drop that database or user, or use a fresh server.",
    6: "Remove it with 'sudo certbot delete', or use a fresh server.",
    7: "Move that folder somewhere else, or use a fresh server.",
    8: "Delete that firewall rule, chain or table ('sudo ufw status numbered', 'sudo ufw delete <number>').",
    9: "An install is half there: run the installer with --uninstall, or remove /etc/msb-cloud.",
}


def remedy(line):
    """What to do about one failed line."""
    if line.endswith(TAKEN_LOCAL):
        return "Stop that program, or run again with --ports <broker>,<sign-up> to give the dongles other ports."
    general = REMEDIES[int(line.split(":", 1)[0].split()[1])]
    if line.endswith(TAKEN):
        return general + (" Other dongle ports (--ports <broker>,<sign-up>) do not help while it listens to the "
                          "outside.")
    return general


def explain(lines):
    """Each failed line with what to do about it."""
    return ["%s\n    What to do: %s" % (line, remedy(line)) for line in lines]


def survey(runner, root="/", dongle_ports=DONGLE_PORTS):
    """Runs every line of the check and collects what the questions need. Changes nothing."""
    found = Survey()
    found.failed += check_os(root)
    found.ssh_ports = ssh_ports(runner)
    if not found.ssh_ports:
        found.failed.append("line 2: the SSH server's ports cannot be read ('sshd -T')")
    found.nginx = installed(runner, "nginx") or installed(runner, "nginx-common")
    nginx_failed = []
    if found.nginx:
        nginx_failed, found.quiet_reply, found.site = nginx_state(runner, root)
    found.failed += check_listening(runner, found.ssh_ports, found.nginx and not nginx_failed, dongle_ports)
    found.failed += check_packages(runner, root)
    found.failed += nginx_failed
    found.mariadb = installed(runner, "mariadb-server")
    if found.mariadb:
        database = check_database(runner)
        if database is None:
            found.db_needs_login = True
        else:
            found.failed += database
    found.failed += check_certbot(root)
    found.failed += check_www(root, found.site)
    found.rules = firewall.status(runner)
    found.ufw_active = firewall.active(runner)
    found.failed += check_firewall(runner, found.rules, found.ssh_ports)
    if os.path.lexists(common.path(root, common.CONF_DIR)):
        found.failed.append("line 9: /etc/msb-cloud/ exists")
    found.failed = explain(found.failed)
    return found


def clean_server(runner, root="/"):
    """The failed lines of design 10.2; empty on a clean server."""
    return survey(runner, root).failed
