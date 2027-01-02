# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# The firewall of design 4.4 and 10.4: what ufw already allows, what the installer adds, and the block of limits in
# ufw's before.rules files.
#
# The rule that nothing there is widened: for a port that already has an allow the installer adds none, and it deletes
# no allow it did not make. The one addition beside an existing allow is a published proxy range the person answered
# yes to at question 13.
import dataclasses
import ipaddress
import shlex

from .common import Stop

BEGIN = "# BEGIN msb-cloud"
END = "# END msb-cloud"

# The application profiles ufw may show in place of port numbers.
APP_PORTS = {"openssh": (22,), "ssh": (22,), "http": (80,), "https": (443,), "nginx http": (80,),
             "nginx https": (443,), "nginx full": (80, 443)}

# Limits of design 9.5 per address: connections at once, new connections (rate, burst), bytes (rate, burst).
LIMITS = {
    "broker": {"conn": 32, "new": ("120/min", 300), "bytes": ("256kb/s", "1mb")},
    "enrol": {"conn": 16, "new": ("30/min", 40), "bytes": ("32kb/s", "64kb")},
    "web": {"conn": 64, "new": ("120/min", 200), "bytes": None},
}


@dataclasses.dataclass(frozen=True)
class Rule:
    """One rule of `ufw show added`. `simple` is False for anything but a plain incoming allow to this machine."""
    ports: tuple = ()            # empty: every port
    source: str = "any"          # "any" (both families), "any4", "any6", or a network in CIDR form
    proto: str = ""              # "tcp", "udp" or "" for both
    comment: str = ""
    simple: bool = True
    raw: str = ""

    def has_family(self, family):
        if self.source == "any":
            return True
        if self.source in ("any4", "any6"):
            return self.source == "any%d" % family
        return ipaddress.ip_network(self.source).version == family

    @property
    def anywhere(self):
        return self.source in ("any", "any4", "any6")


@dataclasses.dataclass(frozen=True)
class Command:
    """One ufw command of the plan; `argv` is also what the manifest records."""
    argv: tuple

    def delete(self):
        """The command that takes this rule out again (a comment is not part of what ufw matches)."""
        words = list(self.argv)
        if "comment" in words:
            words = words[:words.index("comment")]
        return [words[0], "delete"] + words[1:]


def _source(text):
    if text == "any":
        return "any"
    net = ipaddress.ip_network(text, strict=False)
    if net.prefixlen == 0:
        return "any%d" % net.version
    return str(net)


def parse_rule(line):
    """A line of `ufw show added` ("ufw allow ...") as a Rule."""
    words = shlex.split(line)[1:]
    raw = line.strip()
    other = Rule(simple=False, raw=raw)
    if not words or words[0] != "allow":
        return other
    words = words[1:]
    ports, source, proto, comment = (), "any", "", ""
    try:
        i = 0
        while i < len(words):
            word = words[i]
            if word == "in" and words[i + 1:i + 2] != ["on"]:
                i += 1
                continue
            if word == "from":
                source = _source(words[i + 1])
                i += 2
                if words[i:i + 1] == ["port"]:
                    return other         # limits the source port: not a plain allow
                continue
            if word == "to":
                if words[i + 1] not in ("any", "0.0.0.0/0", "::/0"):
                    return other
                i += 2
                continue
            if word == "port":
                ports = tuple(sorted(int(p) for p in words[i + 1].split(",")))
                i += 2
                continue
            if word == "proto":
                proto = words[i + 1]
                i += 2
                continue
            if word == "app":
                ports = APP_PORTS[words[i + 1].lower()]
                proto = "tcp"
                i += 2
                continue
            if word == "comment":
                comment = words[i + 1]
                i += 2
                continue
            if ports:
                return other
            name, slash, kind = word.partition("/")
            if name.lower() in APP_PORTS:
                ports, proto = APP_PORTS[name.lower()], "tcp"
            else:
                ports = tuple(sorted(int(p) for p in name.split(",")))
                proto = kind if slash else proto
            i += 1
    except (IndexError, ValueError, KeyError):
        return other
    return Rule(ports=ports, source=source, proto=proto, comment=comment, raw=raw)


def status(runner):
    """The rules that were added to ufw, active or not."""
    result = runner.run(["ufw", "show", "added"])
    if result.code == 127:
        return []
    if not result.ok:
        raise Stop("the firewall's rules could not be read: %s" % (result.err or result.out).strip())
    return [parse_rule(line) for line in result.out.splitlines() if line.startswith("ufw ")]


def active(runner):
    result = runner.run(["ufw", "status"])
    return result.ok and result.out.lstrip().startswith("Status: active")


def allows(rules, port):
    """The allows that open TCP `port`."""
    return [r for r in rules if r.simple and r.proto in ("", "tcp") and (not r.ports or port in r.ports)]


def parse_ranges(text4, text6):
    """The two published lists of a proxy's ranges (design 4.4) as one list, IPv4 first. Refused when a list is empty,
    holds a line that is no range, holds the other family, or a range wider than /8 (IPv4) or /16 (IPv6)."""
    found = []
    for version, text, widest in ((4, text4, 8), (6, text6, 16)):
        lines = [line.strip() for line in text.splitlines() if line.strip()]
        if not lines:
            raise ValueError("the IPv%d list of ranges is empty" % version)
        for line in lines:
            try:
                net = ipaddress.ip_network(line)
            except ValueError:
                raise ValueError("'%s' is not an address range" % line[:60])
            if net.version != version:
                raise ValueError("'%s' is in the IPv%d list" % (line[:60], version))
            if net.prefixlen < widest:
                raise ValueError("the range %s is wider than /%d" % (net, widest))
            found.append(str(net))
    return found


def within(source, ranges):
    """True when the network `source` lies inside one of `ranges`."""
    net = ipaddress.ip_network(source)
    return any(net.version == r.version and net.subnet_of(r) for r in map(ipaddress.ip_network, ranges))


def compare_web(rules, ranges):
    """Question 13 behind a proxy: (sources of port 443 allows outside the published ranges, published ranges that no
    443 allow covers). Both are empty when there is no allow of 443."""
    current = allows(rules, 443)
    if not current:
        return [], []
    outside = [("anywhere" if r.anywhere else r.source) for r in current
               if r.anywhere or not within(r.source, ranges)]
    sources = [r.source for r in current if not r.anywhere]
    missing = [r for r in ranges if not (sources and within(r, sources))]
    return outside, missing


def _port_allow(port):
    return Command(("ufw", "allow", "%d/tcp" % port))


def _range_allow(source, ports):
    return Command(("ufw", "allow", "from", source, "to", "any", "port", ",".join(map(str, ports)), "proto", "tcp"))


def _has_range(rules, source, port):
    return any(r.source == source for r in allows(rules, port))


def recorded_rules(manifest):
    """The rules the installer made, as Commands."""
    return [Command(tuple(v)) for v in (manifest.values("rule") if manifest else [])]


def plan_rules(existing, a, manifest=None, stage="all"):
    """The allows still to add, given what ufw has (`existing`), the answers and what the manifest already lists.
    stage: "ssh" (design 10.4 step 2), "acme" (port 80 before certbot), "public" (step 7) or "all"."""
    plan = []
    mine = recorded_rules(manifest)

    def add(command):
        if command not in plan:
            plan.append(command)

    if stage in ("ssh", "all"):
        for port in a.ssh_ports:
            if not allows(existing, port):
                add(_port_allow(port))
    if stage == "acme" and a.cert_way == 2 and not allows(existing, 80):
        add(_port_allow(80))
    if stage in ("public", "all"):
        # What an earlier, cut run listed as made is made again where it is not there.
        for command in mine:
            words = command.argv
            if "from" in words:
                source = words[words.index("from") + 1]
                port = int(words[words.index("port") + 1].split(",")[-1])
                if 443 in (port,) and not _has_range(existing, source, port):
                    add(command)
        for port in (a.broker_port, a.enrol_port):
            if not allows(existing, port):
                add(_port_allow(port))
        if a.proxied:
            listed = {c.argv[c.argv.index("from") + 1] for c in mine if "from" in c.argv}
            if not allows(existing, 443) and not listed:
                ports = [p for p in (80, 443) if not allows(existing, p)]
                for source in a.proxy_ranges:
                    add(_range_allow(source, ports))
            else:
                both = any(80 in r.ports for r in allows(existing, 443))
                for source in a.add_ranges:
                    if not _has_range(existing, source, 443):
                        add(_range_allow(source, (80, 443) if both else (443,)))
        else:
            if not allows(existing, 443):
                add(_port_allow(443))
            if a.cert_way == 2 and not allows(existing, 80):
                add(_port_allow(80))
    return plan


def adopted_web(existing, ranges, manifest):
    """Web allows of published ranges that were there before the installer (design 10.4 step 7): msb-ranges --apply
    may delete them later, uninstall leaves them."""
    mine = {tuple(c.argv) for c in recorded_rules(manifest)}
    found = []
    for rule in existing:
        if rule.simple and rule.source in ranges and rule.ports and set(rule.ports) <= {80, 443}:
            command = _range_allow(rule.source, rule.ports)
            if command.argv not in mine:
                found.append(command)
    return found


def limit_ports(a):
    """(port, kind) of every port that has limits: 443 and 80 only where no proxy is in front."""
    ports = [(a.broker_port, "broker"), (a.enrol_port, "enrol")]
    if not a.proxied:
        ports += [(443, "web"), (80, "web")]
    return ports


def limit_block(family, a):
    """The limits of design 9.5 for one address family, between the two marker lines. DROP, not REJECT: nothing is
    answered. The limits of one address hold for a single IPv4 address and for an IPv6 /64."""
    chain = "ufw-before-input" if family == 4 else "ufw6-before-input"
    mask = 32 if family == 4 else 64
    lines = [BEGIN]
    for port, kind in limit_ports(a):
        limit = LIMITS[kind]
        head = "-A %s -p tcp --dport %d" % (chain, port)
        lines.append("%s --syn -m connlimit --connlimit-above %d --connlimit-mask %d -j DROP"
                     % (head, limit["conn"], mask))
        rate, burst = limit["new"]
        lines.append("%s --syn -m hashlimit --hashlimit-above %s --hashlimit-burst %d --hashlimit-mode srcip"
                     " --hashlimit-srcmask %d --hashlimit-name msb%dn%d -j DROP"
                     % (head, rate, burst, mask, family, port))
        if limit["bytes"]:
            rate, burst = limit["bytes"]
            lines.append("%s -m hashlimit --hashlimit-above %s --hashlimit-burst %s --hashlimit-mode srcip"
                         " --hashlimit-srcmask %d --hashlimit-name msb%db%d -j DROP"
                         % (head, rate, burst, mask, family, port))
    lines.append(END)
    return "\n".join(lines) + "\n"


def remove_block(rules_text):
    """The rules file without the installer's block."""
    lines, inside = [], False
    for line in rules_text.splitlines(keepends=True):
        if line.strip() == BEGIN:
            inside = True
        elif line.strip() == END:
            inside = False
        elif not inside:
            lines.append(line)
    if inside:
        raise Stop("a firewall rules file holds '%s' without '%s'" % (BEGIN, END))
    return "".join(lines)


def insert_block(rules_text, block):
    """Puts the block right after the chain declarations of the filter table, before ufw accepts established
    connections; a block that is there is replaced, so nothing is added twice."""
    lines = remove_block(rules_text).splitlines(keepends=True)
    in_filter, after = False, None
    for number, line in enumerate(lines):
        text = line.strip()
        if text == "*filter":
            in_filter = True
        elif in_filter and text.startswith(":"):
            after = number + 1
        elif in_filter and (text.startswith("-") or text == "COMMIT"):
            break
    if after is None:
        raise Stop("a firewall rules file has no chain declarations in its filter table")
    return "".join(lines[:after]) + block + "".join(lines[after:])


_PING = {
    "-A ufw-before-input -p icmp --icmp-type echo-request -j ACCEPT",
    "-A ufw6-before-input -p icmpv6 --icmpv6-type echo-request -j ACCEPT",
}


def _swap_target(rules_text, wanted, old, new):
    out = []
    for line in rules_text.splitlines(keepends=True):
        body = line.rstrip("\n")
        if body in wanted:
            line = body[:-len(old)] + new + line[len(body):]
        out.append(line)
    return "".join(out)


def drop_ping(rules_text):
    """The line that accepts an ICMP echo request into the input chain becomes DROP; the other ICMP lines stay."""
    return _swap_target(rules_text, _PING, "ACCEPT", "DROP")


def restore_ping(rules_text):
    """Undoes drop_ping (uninstall)."""
    return _swap_target(rules_text, {line[:-len("ACCEPT")] + "DROP" for line in _PING}, "DROP", "ACCEPT")
