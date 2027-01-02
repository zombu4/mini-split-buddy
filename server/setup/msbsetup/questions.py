# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# The questions of the installer: a start screen, four numbered questions, one numbered summary and one confirmation.
# Everything that can stop the run over an answer, or over what the machine holds, happens here, before the first
# change. The only thing written here is the draft of the answers (mode 0600, no password and no private key), so that
# a run that stops before step 1 does not ask them again.
import base64
import dataclasses
import datetime
import email.message
import email.utils
import getpass
import ipaddress
import json
import os
import re
import select
import smtplib
import ssl
import sys
import termios

from . import checks, common, firewall
from .common import Answers, Stop

RANGES_URLS = ("https://www.cloudflare.com/ips-v4", "https://www.cloudflare.com/ips-v6")
OUTSIDE_URLS = {4: "https://api.ipify.org", 6: "https://api6.ipify.org"}
# The fixed first bytes of a DER SubjectPublicKeyInfo of an ECDSA P-256 key with an uncompressed point.
P256_PREFIX = bytes.fromhex("3059301306072a8648ce3d020106082a8648ce3d03010703420004")
P256_LENGTH = 91
# Ports the gateway or the database uses itself, which the dongle ports cannot be.
TAKEN_PORTS = (80, 443, 1883, 3306, 18443, 18883, 18884)
# What resolvectl says when the DNS has no such name or no record of the type asked: an answer, not a failed lookup.
NO_RECORD = re.compile(r"'[^']*' not found|does not have any RR|no records found")
# What a person pastes around an answer without meaning to.
WRAPPING = " \t\r\n\"'`\u2018\u2019\u201c\u201d"
MODE_NOTE = "In Cloudflare, SSL/TLS encryption mode must be Full or Full (strict)."
RETRY = "Press Enter to look again, or type another name:"
FRESH_PROMPT = "Type a number to change that answer, y to install, Enter to stop:"
RESUME_PROMPT = "Enter to go on, or a number to change that answer:"

class TtyIO:
    """Questions on the terminal itself: under `curl ... | sudo bash` standard input is the script, not the person."""

    def __init__(self):
        try:
            self.tty_in = open("/dev/tty", "r", encoding="utf-8", errors="replace")
            self.tty_out = open("/dev/tty", "w", encoding="utf-8", errors="replace")
        except OSError:
            raise Stop("there is no terminal to ask the questions on (/dev/tty)")

        # Colour only on a terminal that can show it, and never where NO_COLOR is set (no-color.org).
        self.colour = self.tty_out.isatty() and not os.environ.get("NO_COLOR") and os.environ.get("TERM") != "dumb"

    def _paint(self, code, text):
        """text in one ANSI colour (code like "1;36"), or unchanged without colour."""
        return "\033[%sm%s\033[0m" % (code, text) if self.colour and text else text

    def say(self, text=""):
        """Plain information."""
        self.tty_out.write(text + "\n")
        self.tty_out.flush()

    def warn(self, text=""):
        """A refused answer or a problem to fix, in yellow."""
        self.say(self._paint("1;33", text))

    def good(self, text=""):
        """Something that worked, in green."""
        self.say(self._paint("1;32", text))

    def bad(self, text=""):
        """A step that failed, in red."""
        self.say(self._paint("1;31", text))

    def drop_typed(self):
        """Throws away what was typed before a question was on the screen."""
        termios.tcflush(self.tty_in.fileno(), termios.TCIFLUSH)

    def entered(self):
        """True when the person has pressed Enter since; never waits."""
        if not select.select([self.tty_in], [], [], 0)[0]:
            return False
        self.tty_in.readline()
        return True

    def ask(self, prompt):
        """A question in bold cyan after a blank line, the answer typed after it in the normal colour."""
        self.tty_out.write("\n" + self._paint("1;36", prompt) + " ")
        self.tty_out.flush()
        line = self.tty_in.readline()
        if not line:
            raise Stop("the terminal closed")
        return line.strip()

    def secret(self, prompt):
        """Like ask, not echoed."""
        self.tty_out.write("\n")
        self.tty_out.flush()
        return getpass.getpass(self._paint("1;36", prompt) + " ", stream=self.tty_out)

    def block(self, prompt, hidden=False):
        """A pasted PEM block up to its END line, or one line that is no PEM (a file path). hidden: not echoed."""
        self.say("\n" + self._paint("1;36", prompt))
        fd = self.tty_in.fileno()
        saved = termios.tcgetattr(fd) if hidden else None
        try:
            if hidden:
                quiet = termios.tcgetattr(fd)
                quiet[3] &= ~termios.ECHO
                termios.tcsetattr(fd, termios.TCSAFLUSH, quiet)
            lines = []
            while True:
                line = self.tty_in.readline()
                if not line:
                    raise Stop("the terminal closed")
                line = line.strip()
                if not lines and not line:
                    continue
                lines.append(line)
                if not lines[0].startswith("-----BEGIN") or line.startswith("-----END"):
                    return "\n".join(lines) + "\n"
        finally:
            if hidden:
                termios.tcsetattr(fd, termios.TCSAFLUSH, saved)
                self.say()


def yes(io, prompt):
    """A yes or no question whose default is no."""
    return io.ask(prompt + " (y/N)").lower() in ("y", "yes")


def clean(text):
    """A name, e-mail address, path, key line or number without the spaces, quotes and backticks pasted around it.
    Never used on a password, the database login or a pasted PEM block."""
    return text.strip(WRAPPING)


# ---- names and addresses ------------------------------------------------------------------------------------------

def is_address(text):
    try:
        ipaddress.ip_address(text.strip("[]"))
        return True
    except ValueError:
        return False


def clean_name(text):
    return clean(text).rstrip(".").lower()


def name_fault(name, longest):
    """What is wrong with a server name, or None."""
    if not name:
        return "a name is needed"
    if is_address(name):
        return "an IP address does not work here: the server picks by name"
    if len(name) > longest:
        return "the name is longer than %d characters" % longest
    labels = name.split(".")
    if len(labels) < 2 or not all(re.fullmatch(r"[a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?", label) for label in labels):
        return "this is not a host name (letters, digits, '.' and '-')"
    return None


def usable(address):
    """True for an address the internet can reach; anything else in the DNS answer is ignored."""
    return address.is_global


def look_up(runner, name):
    """(addresses, failures) of a name, asked of the DNS through the system resolver with its cache flushed, so that
    neither /etc/hosts nor an old answer is believed. IPv4 and IPv6 are looked up separately; a lookup that could not
    be made is a failure, not "no address"."""
    found, failures = set(), []
    runner.run(["resolvectl", "flush-caches"])
    for kind, family in (("A", "IPv4"), ("AAAA", "IPv6")):
        result = runner.run(["resolvectl", "query", "--cache=no", "--synthesize=no", "--zone=no", "--legend=no",
                             "--type=" + kind, name])
        if not result.ok:
            said = (result.err or result.out).strip()
            if not NO_RECORD.search(said):
                failures.append("the %s lookup of %s failed: %s" % (family, name, said or "no reply"))
            continue
        # A record line reads "<name> IN A <address>  -- link: <interface>".
        for line in result.out.splitlines():
            words = line.split()
            for number in range(len(words) - 2):
                if words[number:number + 2] == ["IN", kind]:
                    found.add(ipaddress.ip_address(words[number + 2].split("%")[0]))
    return found, failures


def interface_addresses(runner):
    """The global addresses of this machine's interfaces."""
    found = set()
    result = runner.check(["ip", "-o", "addr", "show", "scope", "global"])
    for line in result.out.splitlines():
        words = line.split()
        for family in ("inet", "inet6"):
            if family in words:
                found.add(ipaddress.ip_address(words[words.index(family) + 1].split("/")[0]))
    return found


def outside_address(runner, version):
    """The address this machine is seen from outside, or None: only the whole reply being one global address counts."""
    result = runner.run(["curl", "-fsS", "-%d" % version, "--max-time", "10", OUTSIDE_URLS[version]])
    if not result.ok:
        return None
    try:
        address = ipaddress.ip_address(result.out)
    except ValueError:
        return None
    return address if address.version == version and address.is_global else None


def fetch_ranges(runner):
    texts = []
    for url in RANGES_URLS:
        result = runner.run(["curl", "-fsS", "--max-time", "20", url])
        if not result.ok:
            raise Stop("Cloudflare's address list %s could not be read" % url)
        texts.append(result.out)
    try:
        return firewall.parse_ranges(*texts)
    except ValueError as error:
        raise Stop("Cloudflare's address lists are not usable: %s" % error)


def _shown(addresses):
    return ", ".join(sorted(map(str, addresses))) or "none"


def server_address(runner):
    """This server's address as the person has to put it into the DNS."""
    found = [a for a in interface_addresses(runner) if usable(a)]
    if not found:
        found = [a for a in (outside_address(runner, 4),) if a]
    return _shown(found) if found else "this server's public address"


def in_ranges(address, ranges):
    return any(address.version == n.version and address in n for n in map(ipaddress.ip_network, ranges))


def ask_web(io, runner, site=None, name=""):
    """Question 1: (web name, behind Cloudflare, its addresses, the published ranges). Whether the name goes through
    Cloudflare is read from its addresses: all inside the published ranges, or none. `name`: look this one up without
    asking for it first."""
    ranges = None
    while True:
        if not name:
            name = clean_name(io.ask("Website name:"))
        fault = name_fault(name, 100)
        if not fault and site and clean_name(site.server_name) != name:
            fault = ("The web server here already holds a site for %s, so that is the name to give. (Ctrl-C stops; "
                     "nothing has been changed.)" % site.server_name)
        if fault:
            io.warn(fault)
            name = ""
            continue
        found, failures = look_up(runner, name)
        public = {a for a in found if usable(a)}
        if failures:
            io.warn("; ".join(failures) + ". Check this server's network and the name.")
        elif not found:
            io.warn("%s has no address yet. Point it at this server (%s) in your DNS, then press Enter to look again."
                    % (name, server_address(runner)))
        elif not public:
            io.warn("%s has only addresses the internet cannot reach (%s). Point it at this server (%s) in your DNS."
                    % (name, _shown(found), server_address(runner)))
        else:
            if ranges is None:
                ranges = fetch_ranges(runner)
            inside = {a for a in public if in_ranges(a, ranges)}
            if inside == public:
                io.say("%s goes through Cloudflare's proxy." % name)
                return name, True, public, ranges
            if not inside:
                io.say("%s does not go through Cloudflare: it points straight at %s." % (name, _shown(public)))
                return name, False, public, ranges
            io.warn("%s has some addresses at Cloudflare and some not (at Cloudflare: %s; not: %s). Fix the DNS record, "
                    "then press Enter to look again, or type another name."
                    % (name, _shown(inside), _shown(public - inside)))
        typed = clean_name(io.ask(RETRY))
        name = typed or name


def dongle_fault(runner, name, web_name, proxied, web_addresses, ranges):
    """(what is wrong with where the dongle name points or None, True when this machine is behind a translated
    address)."""
    found, failures = look_up(runner, name)
    if failures:
        return "; ".join(failures) + ".", False
    addresses = {a for a in found if usable(a)}
    if not found:
        return "%s does not resolve. Point it at this server (%s) in your DNS." % (name, server_address(runner)), False
    if not addresses:
        return ("%s has only addresses the internet cannot reach (%s). Point it at this server."
                % (name, _shown(found))), False
    if proxied and any(in_ranges(a, ranges) for a in addresses):
        return ("%s goes through Cloudflare's proxy. In Cloudflare's DNS set it to DNS only (grey cloud)." % name), False
    local = interface_addresses(runner)
    outside, translated = {}, False
    for address in addresses:
        if address in local:
            continue
        version = address.version
        if version not in outside:
            outside[version] = outside_address(runner, version)
        if outside[version] is None:
            return ("%s: the outside IPv%d address could not be read (asked %s).\nThe name has %s; this machine's "
                    "interfaces have %s." % (name, version, OUTSIDE_URLS[version], _shown(addresses),
                                             _shown(local))), False
        if outside[version] != address:
            return ("%s does not point at this machine.\nThe name has %s; this machine's interfaces have %s; seen "
                    "from outside it is %s.\nSet the name to this machine's address."
                    % (name, _shown(addresses), _shown(local), _shown(a for a in outside.values() if a))), False
        translated = True
    if not proxied and addresses != web_addresses:
        return ("Without Cloudflare %s and %s must have the same addresses.\nWebsite name: %s. Dongle name: %s."
                % (web_name, name, _shown(web_addresses), _shown(addresses))), False
    return None, translated


def ask_dongle_name(io, runner, web_name, proxied, web_addresses, ranges=(), name="", ports=(8883, 8884)):
    """Question 2. `name`: try this one without asking for it first."""
    default = web_name if not proxied and len(web_name) <= 64 else ""
    if proxied:
        # Said before the question, so it is plain why a second name is asked for and how it must be set.
        io.say("The dongles cannot go through Cloudflare's proxy, so they connect to a second name of their own. In "
               "Cloudflare's DNS that name is set to DNS only (grey cloud) and points straight at this server. Only "
               "the dongle ports answer on it; it shows no website. Example: dongles.example.com")
    elif default:
        io.say("The name the dongles connect to. Press Enter to use the website name (%s)." % default)
    else:
        io.say("The name the dongles connect to. Example: dongles.example.com")
    if len(web_name) > 64:
        io.say("The website name is longer than 64 characters; the dongle name has to be 64 or fewer.")
    while True:
        if not name:
            name = clean_name(io.ask("Dongle name:") or default)
        fault = name_fault(name, 64)
        if not fault and proxied and name == web_name:
            fault = ("%s is the website's name, which goes through Cloudflare; give the second name, the one set to "
                     "DNS only" % web_name)
        if fault:
            io.warn(fault)
            name = ""
            continue
        fault, translated = dongle_fault(runner, name, web_name, proxied, web_addresses, ranges)
        if not fault:
            if translated:
                io.say("This machine sits behind a translated address: your provider or router must pass ports %d, %d, "
                       "443 and, for Let's Encrypt, 80 to it." % ports)
            return name
        io.warn(fault + " (Ctrl-C stops; nothing has been changed.)")
        name = clean_name(io.ask(RETRY)) or name


# ---- the website's certificate ------------------------------------------------------------------------------------

def check_pair(runner, cert_pem, key_pem, web_name):
    """What is wrong with a certificate and key for the website, or None (design 10.3 question 5)."""
    if "ENCRYPTED" in key_pem:
        return "the private key has a passphrase"
    cert_public = runner.run(["openssl", "x509", "-pubkey", "-noout"], input=cert_pem)
    if not cert_public.ok:
        return "the certificate cannot be read"
    key_public = runner.run(["openssl", "pkey", "-pubout", "-passin", "pass:"], input=key_pem)
    if not key_public.ok:
        return "the private key cannot be read (a passphrase, or not a key)"
    if cert_public.out.strip() != key_public.out.strip():
        return "the key does not belong to the certificate"
    names = runner.run(["openssl", "x509", "-noout", "-ext", "subjectAltName"], input=cert_pem)
    host = runner.run(["openssl", "x509", "-noout", "-checkhost", web_name], input=cert_pem)
    if "DNS:" not in names.out or "does match" not in host.out:
        return "the certificate does not name %s" % web_name
    if not runner.run(["openssl", "x509", "-noout", "-checkend", "0"], input=cert_pem).ok:
        return "the certificate has expired"
    start = runner.run(["openssl", "x509", "-noout", "-startdate"], input=cert_pem)
    try:
        when = datetime.datetime.strptime(start.out.strip().split("=", 1)[1], "%b %d %H:%M:%S %Y GMT")
    except (IndexError, ValueError):
        return "the certificate's start date cannot be read"
    if when.replace(tzinfo=datetime.timezone.utc) > datetime.datetime.now(datetime.timezone.utc):
        return "the certificate is not valid yet"
    return None


def _read_given(io, text):
    """A pasted block as it is, or (contents, path) of the file a single line names."""
    if text.startswith("-----BEGIN"):
        return text, ""
    where = clean(text)
    try:
        with open(where, encoding="ascii", errors="strict") as f:
            return f.read(), os.path.abspath(where)
    except (OSError, ValueError) as error:
        io.warn("cannot read that file: %s" % error)
        return None, ""


def ask_pair(io, runner, web_name, found=None):
    """A certificate and key, pasted or as two paths, checked. Returns (certificate, key); `found` receives the paths
    of those given as files (cert_path, key_path)."""
    while True:
        cert, cert_path = _read_given(io, io.block("Paste the certificate (up to its END line), or give its file path:"))
        if cert is None:
            continue
        key, key_path = _read_given(io, io.block("Paste the private key (not shown), or give its file path:",
                                                 hidden=True))
        if key is None:
            continue
        fault = check_pair(runner, cert, key, web_name)
        if not fault:
            if found is not None:
                found.update(cert_path=cert_path, key_path=key_path)
            return cert, key
        io.warn("Refused: %s." % fault)


def http80_possible(rules, addresses):
    """Way 2 needs Let's Encrypt to get in on port 80, and the installer adds no allow beside one that is there."""
    present = firewall.allows(rules, 80)
    if not present:
        return True
    return all(any(r.anywhere and r.has_family(version) for r in present)
               for version in {a.version for a in addresses})


def end_date(runner, cert_pem):
    """The end date of a certificate as YYYY-MM-DD, or "" when it cannot be read."""
    result = runner.run(["openssl", "x509", "-noout", "-enddate"], input=cert_pem)
    try:
        when = datetime.datetime.strptime(result.out.strip().split("=", 1)[1], "%b %d %H:%M:%S %Y GMT")
    except (IndexError, ValueError):
        return ""
    return when.strftime("%Y-%m-%d")


def ask_certificate(io, runner, a, survey, web_addresses, root, record=None):
    """Question 3 into `a`. `record` receives what the draft keeps (never the key)."""
    record = {} if record is None else record
    if survey.site:
        # Says which certificate is meant (its files, issuer and end date) before asking, so it is plain that this
        # is the one the existing site for this name uses, not something left over.
        cert = common.read_text(root, survey.site.cert, "")
        key = common.read_text(root, survey.site.key, "")
        facts = runner.run(["openssl", "x509", "-noout", "-issuer"], input=cert)
        issuer = facts.out.partition("=")[2].strip() if facts.ok else ""
        until = end_date(runner, cert)
        io.say("The web server already has a site for %s, with the certificate %s and key %s%s%s."
               % (a.web_name, survey.site.cert, survey.site.key, ", issued by %s" % issuer if issuer else "",
                  ", valid until %s" % until if until else ""))
        io.say("Example answer: y (a bare Enter does the same)")
        if clean(io.ask("Keep using it? (Y/n)")).lower() not in ("n", "no"):
            fault = check_pair(runner, cert, key, a.web_name)
            if not fault:
                a.cert_way, a.cert_pem, a.key_pem, a.cert_from = 1, cert, key, "site"
                record.update(cert_from="site")
                return
            io.warn("That certificate cannot be used: %s." % fault)
    offer_le = not a.proxied and http80_possible(survey.rules, web_addresses)
    if not a.proxied and not offer_le:
        io.warn("Let's Encrypt is not possible with these port 80 rules: %s"
                % "; ".join(r.raw for r in firewall.allows(survey.rules, 80)))
    way = "2"                                   # your own certificate
    if offer_le:
        io.say("1 = free Let's Encrypt certificate (Enter), 2 = your own certificate")
        io.say("Press Enter for a free Let's Encrypt certificate (needs an e-mail address). By choosing it you agree "
               "to Let's Encrypt's terms: https://letsencrypt.org/repository/")
        io.say("Example answer: 1")
        way = ""
        while way not in ("1", "2"):
            way = clean(io.ask("Certificate (1 or 2):")) or "1"
    if way == "1":
        while True:
            default = a.admin_email
            prompt = "E-mail address for Let's Encrypt%s:" % (" [%s]" % default if default else "")
            address = clean(io.ask(prompt)).lower() or default
            if valid_email(address):
                break
            io.warn("that is not an e-mail address")
        a.cert_way, a.le_email, a.cert_pem, a.key_pem, a.cert_from = 2, address, "", "", ""
        record.update(cert_from="le", le_email=address)
        return
    if a.proxied:
        io.say("Paste the Cloudflare Origin certificate, or give the path of its file; then its key the same way. "
               "Cloudflare makes both: Dashboard, SSL/TLS, Origin Server, Create certificate.")
    else:
        io.say("Your certificate and its key (no passphrase), pasted or as file paths.")
    io.say("Example answer, as file paths: /root/site.pem for the certificate, then /root/site.key for the key.")
    paths = {}
    a.cert_pem, a.key_pem = ask_pair(io, runner, a.web_name, paths)
    a.cert_way, a.cert_from = 1, ""
    if paths.get("cert_path") and paths.get("key_path"):
        record.update(cert_from="files", cert_path=paths["cert_path"], key_path=paths["key_path"])
    else:
        record.update(cert_from="pasted", cert_pem=a.cert_pem)


def read_ca(runner, where):
    """The PEM text of a CA file for authenticated origin pulls."""
    where = clean(where)
    try:
        with open(where, encoding="ascii") as f:
            text = f.read()
    except (OSError, ValueError) as error:
        raise Stop("cannot read the CA file %s: %s. Nothing was changed." % (where, error))
    if not runner.run(["openssl", "x509", "-noout"], input=text).ok:
        raise Stop("%s holds no certificate. Give the CA file of Cloudflare's Authenticated Origin Pulls. Nothing "
                   "was changed." % where)
    return text


# ---- reply text, spare key ----------------------------------------------------------------------------------------

def reply_text_ok(text):
    """Printable ASCII without quotes, backslash or '$' (headers-more expands variables), at most 64 characters."""
    return 0 < len(text) <= 64 and all(32 <= ord(c) <= 126 and c not in "\"'\\$" for c in text)


def spare_der(line):
    """The DER bytes of a spare public line (design 7.3), or None when it is no P-256 public key."""
    try:
        der = base64.b64decode(line.strip(), validate=True)
    except ValueError:
        return None
    return der if len(der) == P256_LENGTH and der.startswith(P256_PREFIX) else None


def check_spare(runner, line):
    """True for a line that is a P-256 public key (the point has to lie on the curve)."""
    if spare_der(line) is None:
        return False
    pem = "-----BEGIN PUBLIC KEY-----\n%s\n-----END PUBLIC KEY-----\n" % line.strip()
    return runner.run(["openssl", "pkey", "-pubin", "-pubcheck", "-noout"], input=pem).ok


# ---- mail ----------------------------------------------------------------------------------------------------------

def send_test_mail(mail, to):
    """Sends one mail through the account `mail`; raises OSError or smtplib.SMTPException."""
    message = email.message.EmailMessage()
    message["From"] = mail["sender"]
    message["To"] = to
    message["Date"] = email.utils.formatdate()
    message["Message-ID"] = email.utils.make_msgid(domain=mail["sender"].rpartition("@")[2] or "localhost")
    message["Subject"] = "Mini Split Buddy gateway: test mail"
    message.set_content("This is the test mail of your gateway server. If it arrived, answer yes at the terminal.\n")
    context = ssl.create_default_context()
    if mail["security"] == "tls":
        connection = smtplib.SMTP_SSL(mail["host"], mail["port"], timeout=30, context=context)
    else:
        connection = smtplib.SMTP(mail["host"], mail["port"], timeout=30)
    with connection:
        if mail["security"] == "starttls":
            connection.starttls(context=context)
        connection.login(mail["user"], mail["password"])
        connection.send_message(message)


def valid_email(text):
    return len(text) <= 254 and re.fullmatch(r"[^@\s]+@[^@\s]+\.[^@\s]+", text) is not None


def ask_mail_account(io, send=send_test_mail):
    """The SMTP account and its test mail. None unless the person says the mail arrived."""
    host = clean(io.ask("SMTP host:"))
    port = clean(io.ask("SMTP port [587]:")) or "587"
    security = clean(io.ask("STARTTLS or TLS [starttls]:")).lower() or "starttls"
    user = io.ask("SMTP user name:")
    password = io.secret("SMTP password:")
    sender = clean(io.ask("Sender address:"))
    to = clean(io.ask("Send a test mail to:"))
    if not (host and user and port.isdigit() and 1 <= int(port) <= 65535 and security in ("starttls", "tls")
            and valid_email(sender) and valid_email(to)):
        io.warn("Those answers do not make a mail account.")
        return None
    mail = {"host": host, "port": int(port), "security": security, "user": user, "password": password,
            "sender": sender}
    try:
        send(mail, to)
    except (OSError, smtplib.SMTPException, ValueError) as error:
        io.warn("The test mail failed: %s" % error)
        return None
    return mail if yes(io, "Did it arrive?") else None


# ---- the sign-in, database, SSH ------------------------------------------------------------------------------------

def ask_admin(io, user="", address="", change=False, keep=None):
    """Question 4: (user name, e-mail, password); the rules of design 6.1. A user name or address that is known already
    is not asked again; with `change` both are asked, the known ones as defaults. `keep` is called with each answer
    as soon as it is given (never with the password)."""
    keep = keep or (lambda **values: None)
    while change or not re.fullmatch(r"[A-Za-z0-9._-]{3,32}", user):
        typed = clean(io.ask("User name%s:" % (" [%s]" % user if change and user else "")))
        name = typed or (user if change else "")
        if re.fullmatch(r"[A-Za-z0-9._-]{3,32}", name):
            user = name
            keep(admin_user=user)
            break
        io.warn("3 to 32 letters, digits, '.', '_' or '-'")
    if address and not change:
        io.say("Your e-mail address: %s" % address)
    while change or not valid_email(address):
        typed = clean(io.ask("E-mail address%s:" % (" [%s]" % address if change and address else ""))).lower()
        value = typed or (address if change else "")
        if valid_email(value):
            address = value
            keep(admin_email=address)
            break
        io.warn("that is not an e-mail address")
    while True:
        password = io.secret("Password (12 to 128 characters):")
        if not 12 <= len(password) <= 128:
            io.warn("12 to 128 characters")
        elif io.secret("The same again:") != password:
            io.warn("the two differ")
        else:
            return user, address, password


def ask_db_login(io, runner):
    """Where the local root login is refused: the login, after line 5 passed with it."""
    io.say("MariaDB does not let root in over its socket; give an administrator login (it is not stored).")
    while True:
        user = io.ask("MariaDB administrator (empty: stop):")
        if not user:
            raise Stop("no database login: nothing was changed")
        login = (user, io.secret("Its password:"))
        failed = checks.check_database(runner, login)
        if failed is None:
            io.warn("that login was refused")
            continue
        if failed:
            raise Stop("\n".join(checks.explain(failed)))
        return login


def plain_address(text):
    """An address as ipaddress, an IPv4-mapped one read as IPv4; None for anything else."""
    try:
        address = ipaddress.ip_address(text.strip("[]").split("%")[0])
    except ValueError:
        return None
    return getattr(address, "ipv4_mapped", None) or address


def peer(runner, from_value, ssh_ports):
    """(address, server port) of the person's own SSH connection, or None when SSH_CONNECTION (`from_value`) names no
    connection that is established now."""
    words = (from_value or "").split()
    if not words:
        return None
    wanted = plain_address(words[0])
    if wanted is None:
        return None
    client_port = words[1] if len(words) == 4 else None
    server_port = int(words[3]) if len(words) == 4 and words[3].isdigit() else None
    result = runner.run(["ss", "-H", "-t", "-n", "state", "established"])
    for line in result.out.splitlines() if result.ok else []:
        fields = line.split()
        if len(fields) < 4:
            continue
        local_port = fields[2].rpartition(":")[2]
        address, _, port = fields[3].rpartition(":")
        if plain_address(address) != wanted or not local_port.isdigit():
            continue
        if int(local_port) in ssh_ports:
            return wanted, int(local_port)
        if int(local_port) == server_port and port == client_port:
            return wanted, server_port
    return None


def parse_sources(text):
    """The list of msb-ssh-limit: addresses and ranges, separated by spaces or commas. ValueError for anything else."""
    sources = []
    for word in re.split(r"[\s,]+", text.strip()):
        if word:
            net = ipaddress.ip_network(word, strict=False)
            if net.prefixlen == 0:
                raise ValueError("'%s' is everywhere" % word)
            sources.append(str(net.network_address) if net.prefixlen == net.max_prefixlen else str(net))
    return sources


def covers(sources, address):
    return any(address in ipaddress.ip_network(s) for s in sources)


def ssh_guard(runner, a, survey):
    """Asks nothing. The port of the person's own connection counts as an SSH port, so that it gets an allow; and where
    the firewall is off and its SSH rules name other addresses than the person's, switching it on would lock them out,
    so the run stops here."""
    found = peer(runner, a.from_value, a.ssh_ports)
    if found and found[1] not in a.ssh_ports:
        a.ssh_ports = sorted(a.ssh_ports + [found[1]])
    present = [r for port in a.ssh_ports for r in firewall.allows(survey.rules, port)]
    if (present and not any(r.anywhere for r in present) and not survey.ufw_active and found
            and not covers([r.source for r in present], found[0])):
        raise Stop("The firewall is off and its SSH rules do not name your address %s: switching it on would lock "
                   "you out. Add a rule for it first." % found[0])


# ---- the options of the command line -------------------------------------------------------------------------------

@dataclasses.dataclass
class Options:
    """What the installer's command line gives in place of a question; None: not given."""
    ports: tuple = None          # (broker, sign-up)
    reply_text: str = None
    proxy_ca: str = None         # the PEM text of the file of --origin-pull-ca
    spare_key: str = None

    def fields(self):
        """{field of Answers: value} of those given."""
        found = {}
        if self.ports:
            found["broker_port"], found["enrol_port"] = self.ports
        for name in ("reply_text", "proxy_ca", "spare_key"):
            if getattr(self, name) is not None:
                found[name] = getattr(self, name)
        return found


def read_options(runner, ssh_ports, ports=None, server_name=None, ca_path=None, spare=None):
    """--ports, --server-name, --origin-pull-ca and --spare, checked like answers, before any change."""
    given = Options()
    if ports is not None:
        words = [clean(w) for w in clean(ports).split(",")]
        taken = set(TAKEN_PORTS) | set(ssh_ports)
        if (len(words) != 2 or words[0] == words[1]
                or not all(w.isdigit() and 1 <= int(w) <= 65535 and int(w) not in taken for w in words)):
            raise Stop("--ports takes <broker>,<sign-up>: two different ports from 1 to 65535, none of %s. Nothing was "
                       "changed." % ", ".join(map(str, sorted(taken))))
        given.ports = (int(words[0]), int(words[1]))
    if server_name is not None:
        if not reply_text_ok(server_name):
            raise Stop("--server-name takes printable characters without quotes, backslash or $, at most 64. Nothing "
                       "was changed.")
        given.reply_text = server_name
    if ca_path is not None:
        given.proxy_ca = read_ca(runner, ca_path)
    if spare is not None:
        line = clean(spare)
        if not check_spare(runner, line):
            raise Stop("--spare takes the public line tools/make_cloud_key.py printed; that is not the line of a P-256 "
                       "public key. Nothing was changed.")
        given.spare_key = line
    return given


def same_options(options, a):
    """A resumed run keeps its answers: an option that says something else is refused."""
    shown = {"broker_port": "--ports", "enrol_port": "--ports", "reply_text": "--server-name",
             "proxy_ca": "--origin-pull-ca", "spare_key": "--spare"}
    for name, value in options.fields().items():
        stored = getattr(a, name)
        if value != stored:
            what = "no %s" % shown[name] if stored == "" else "another %s" % shown[name]
            if name in ("broker_port", "enrol_port"):
                what = "--ports %d,%d" % (a.broker_port, a.enrol_port)
            elif name == "reply_text":
                what = "--server-name '%s'" % stored
            raise Stop("already installed with %s: leave %s out, or uninstall first. Nothing was changed."
                       % (what, shown[name]))


# ---- the draft ------------------------------------------------------------------------------------------------------

class Draft:
    """The answers of a run that has not reached step 1, kept from the moment they are given: root's alone, without the
    password, the database login or a private key. Step 1 removes it."""

    def __init__(self, root):
        self.root = root
        try:
            values = json.loads(common.read_text(root, common.DRAFT, "{}"))
        except ValueError:
            values = {}
        self.values = values if isinstance(values, dict) else {}

    def keep(self, **values):
        self.values.update(values)
        common.write_file(self.root, common.DRAFT, json.dumps(self.values, indent=1, sort_keys=True) + "\n", 0o600)


# ---- the start screen ------------------------------------------------------------------------------------------------

def start_screen(io, ports):
    io.say("""Mini Split Buddy cloud gateway installer

This puts a website and a dongle connection point on this server, so you can
reach your Mini Split Buddy dongles from anywhere.

You need:
  - a website name pointing at this server, e.g. control.example.com
  - a second name for the dongles if the website is behind Cloudflare,
    e.g. dongles.example.com (DNS only, grey cloud)
  - if behind Cloudflare: a Cloudflare Origin certificate (Dashboard, SSL/TLS,
    Origin Server, Create certificate), and SSL/TLS encryption mode Full or
    Full (strict)
  - if this server sits behind a router or a provider's firewall: ports 443,
    %d and %d (and 80 for Let's Encrypt) passed to it
  - if you want a spare server key: add --spare '<line>' to this command, best
    given now, before dongles are added

4 questions, then the install takes a few minutes. Nothing changes on this
server until you say yes to the install.""" % ports)


def heading(io, number, title, sentence=""):
    io.say("")
    io.say("Question %d of 4: %s" % (number, title))
    if sentence:
        io.say(sentence)


# ---- the summary and its one confirmation ---------------------------------------------------------------------------

class Setup:
    """The answers being collected or reviewed, with what the questions need to ask one of them again."""

    def __init__(self, io, runner, a, survey, root="/", manifest=None, restore=False, resumed=False, package=None,
                 options=None, draft=None):
        self.io, self.runner, self.a, self.survey, self.root = io, runner, a, survey, root
        self.manifest, self.restore, self.resumed, self.package = manifest, restore, resumed, package
        self.options = options or Options()
        self.draft = draft
        self.web_addresses = set()           # looked up by question 1; a resumed run looks only when it has to

    def keep(self, **values):
        if self.draft:
            self.draft.keep(**values)

    def done(self, step):
        return bool(self.manifest) and self.manifest.has("step", step)

    # -- the four questions ------------------------------------------------------------------------------------------

    def look_at_web(self, name):
        """Question 1 (with `name`: only the look into the DNS): (name, proxied, addresses, ranges)."""
        name, proxied, addresses, ranges = ask_web(self.io, self.runner, self.survey.site, name)
        if self.a.proxy_ca and not proxied:
            raise Stop("--origin-pull-ca is only for a website behind Cloudflare, and %s does not go through it. "
                       "Nothing was changed." % name)
        return name, proxied, addresses, ranges

    def set_web(self, name, proxied, addresses, ranges):
        a = self.a
        if proxied != a.proxied:
            a.firewall_approved, a.add_ranges = [], []
        a.web_name, a.proxied = name, proxied
        a.proxy_ranges = list(ranges) if proxied else []
        self.web_addresses = addresses
        self.keep(web_name=name, proxied=proxied)

    def dongle(self, name=""):
        a = self.a
        if not a.proxied and not self.web_addresses:
            self.web_addresses = {x for x in look_up(self.runner, a.web_name)[0] if usable(x)}
        a.dongle_name = ask_dongle_name(self.io, self.runner, a.web_name, a.proxied, self.web_addresses,
                                        a.proxy_ranges, name, (a.broker_port, a.enrol_port))
        self.keep(dongle_name=a.dongle_name)

    def certificate(self):
        if not self.a.proxied and not self.web_addresses:
            self.web_addresses = {x for x in look_up(self.runner, self.a.web_name)[0] if usable(x)}
        record = {}
        ask_certificate(self.io, self.runner, self.a, self.survey, self.web_addresses, self.root, record)
        self.keep(**record)

    def certificate_from_draft(self):
        """True when the certificate answered in an earlier run can be taken; only a pasted key is asked again."""
        a, values = self.a, self.draft.values
        kind = values.get("cert_from")
        if kind == "le":
            if a.proxied or not http80_possible(self.survey.rules, self.web_addresses):
                return False
            a.cert_way, a.le_email = 2, values.get("le_email", "")
            return valid_email(a.le_email)
        cert, key = "", ""
        if kind == "site" and self.survey.site:
            cert = common.read_text(self.root, self.survey.site.cert, "")
            key = common.read_text(self.root, self.survey.site.key, "")
        elif kind == "files":
            try:
                with open(values["cert_path"], encoding="ascii") as f, open(values["key_path"], encoding="ascii") as g:
                    cert, key = f.read(), g.read()
            except (OSError, ValueError, KeyError):
                return False
        elif kind == "pasted":
            cert = values.get("cert_pem", "")
            self.io.say("The certificate pasted before is kept; its private key is not stored.")
            key, _ = _read_given(self.io, self.io.block(
                "Paste the private key (not shown), or give its file path:", hidden=True))
        if not cert or not key or check_pair(self.runner, cert, key, a.web_name):
            return False
        a.cert_way, a.cert_pem, a.key_pem = 1, cert, key
        a.cert_from = "site" if kind == "site" else ""
        return True

    def keep_certificate(self):
        """After the website name changed: the certificate stays where it still fits, else question 3 again."""
        a = self.a
        if a.cert_way == 2 and not a.proxied:
            return
        cert = a.cert_pem or common.read_text(self.root, common.WEB_CRT, "")
        names = self.runner.run(["openssl", "x509", "-noout", "-checkhost", a.web_name], input=cert)
        if a.cert_way == 1 and cert and "does match" in names.out:
            return
        self.io.say("The certificate does not fit the new website name.")
        self.certificate()

    def change_web(self, name=""):
        """A change of line 1 (no name) or line 2 (the same name, looked up again)."""
        old = (self.a.web_name, self.a.proxied)
        found = self.look_at_web(name)
        if self.done(2) and found[1] != old[1]:
            self.io.warn("The firewall is set up already for a website %s Cloudflare. %s"
                         % ("behind" if old[1] else "without", self.too_late()))
            return
        self.set_web(*found)
        if (self.a.web_name, self.a.proxied) != old:
            self.dongle(self.a.dongle_name)
            self.keep_certificate()

    def change_admin(self):
        a = self.a
        a.admin_user, a.admin_email, password = ask_admin(self.io, a.admin_user, a.admin_email, True, self.keep)
        if self.resumed:
            from . import steps
            a.admin_hash = steps.hash_password(self.runner, self.package, password)
        else:
            a.admin_password = password

    def too_late(self):
        """What to do about an answer whose step has run."""
        text = "It is already done; uninstall to change it: run the same command again with --uninstall added"
        if self.manifest and self.manifest.has("package", "mosquitto"):
            text += ", then 'sudo apt-get purge mosquitto' and 'sudo rm -r /etc/mosquitto', then install again"
        return text + "."

    # -- the firewall -------------------------------------------------------------------------------------------------

    def plan(self):
        """The firewall commands still to run. Missing Cloudflare ranges are added without a question only where every
        443 rule that is there is itself a published range: the port is Cloudflare's alone already."""
        a = self.a
        if self.done(7):
            return []
        if a.proxied:
            outside, missing = firewall.compare_web(self.survey.rules, a.proxy_ranges)
            listed = {c.argv[c.argv.index("from") + 1] for c in firewall.recorded_rules(self.manifest)
                      if "from" in c.argv}
            if not (self.resumed and a.firewall_approved):
                missing_new = [r for r in missing if r not in listed]
                if missing_new:
                    outside += [r.source for r in firewall.allows(self.survey.rules, 443)
                                if not r.anywhere and r.source not in a.proxy_ranges and r.source not in outside]
                a.add_ranges = missing_new
            else:
                # A resumed run: the ranges were settled in the earlier run.
                a.add_ranges = [r for r in a.add_ranges if r in missing]
            if outside:
                raise Stop("Port 443 is allowed from sources that are not Cloudflare's published ranges: %s\nNarrow "
                           "those rules, then run the installer again. Nothing was changed." % ", ".join(outside))
        return firewall.plan_rules(self.survey.rules, a, self.manifest)

    def reaches(self, port, added):
        """Who can reach `port` once the commands `added` have run."""
        rules = self.survey.rules + [firewall.parse_rule(" ".join(c.argv)) for c in added]
        allowed = firewall.allows(rules, port)
        if not allowed:
            return "nobody"
        if any(r.anywhere for r in allowed):
            return "anyone"
        if self.a.proxied and all(firewall.within(r.source, self.a.proxy_ranges) for r in allowed):
            return "only Cloudflare"
        return "only " + ", ".join(sorted({r.source for r in allowed}))

    def firewall_lines(self, plan):
        a = self.a
        added = firewall.recorded_rules(self.manifest) + plan
        lines = []
        if not self.survey.ufw_active and not self.done(2):
            lines.append("switches the firewall (ufw) on; it is off now")
        ranged = {}
        for command in plan:
            words = command.argv
            if "from" in words:
                ranged.setdefault(words[words.index("port") + 1], []).append(words[words.index("from") + 1])
                continue
            port = int(words[2].split("/")[0])
            if port in a.ssh_ports:
                lines.append("adds an allow for SSH on port %d" % port)
            else:
                lines.append("opens port %d to anyone" % port)
        for ports, sources in ranged.items():
            lines.append("lets these Cloudflare ranges reach port %s: %s"
                         % (ports.replace(",", " and "), ", ".join(sources)))
        if not plan:
            lines.append("adds no new opening")
        lines.append("drops other incoming connections and ping")
        lines.append("then port 443 is open to %s, port 80 to %s" % (self.reaches(443, added), self.reaches(80, added)))
        lines.append("limits connections and their rate on ports %s"
                     % ", ".join(str(p) for p, _ in firewall.limit_ports(a)))
        lines.append("SSH stays as it is" if not a.ssh_sources else
                     "last of all, SSH is limited to: %s" % ", ".join(a.ssh_sources))
        return lines

    # -- the summary --------------------------------------------------------------------------------------------------

    def certificate_text(self):
        a = self.a
        if self.restore:
            what = "the one of the backup"
        elif a.cert_way == 2:
            return "a free one from Let's Encrypt (%s)" % a.le_email
        elif a.cert_from == "site":
            what = "the one already on this server"
        else:
            what = "your own"
        until = end_date(self.runner, a.cert_pem or common.read_text(self.root, common.WEB_CRT, ""))
        return what + (", valid until %s" % until if until else "")

    def changeable(self, step, change):
        """`change`, or why the answer cannot be changed any more."""
        if self.restore:
            return "That is taken from the backup."
        if self.resumed and self.done(step):
            return self.too_late()
        return change

    def items(self, plan):
        """[(label, [text lines], change)] of the summary; `change` is a call, or the reason why there is none."""
        a = self.a
        given = "That comes from the command line: stop, and run the command again without it or with another value."
        if self.resumed:
            given = "That comes from the command line. " + self.too_late()
        cloudflare = ["no: %s does not go through Cloudflare" % a.web_name]
        if a.proxied:
            cloudflare = ["yes: %s goes through Cloudflare's proxy" % a.web_name, MODE_NOTE]
        web = self.changeable(3, self.change_web)
        if web == self.change_web and self.resumed and common.read_text(self.root, common.WEB_ENV) is not None:
            web = self.too_late()                    # step 3 wrote the name already
        admin = self.changeable(3, self.change_admin)
        if admin == self.change_admin and self.resumed and not a.admin_hash:
            admin = self.too_late()                  # the account exists
        proxy = self.changeable(2, lambda: self.change_web(a.web_name))
        if callable(proxy) and not callable(web):
            proxy = web
        who = "%s (administrator), %s" % (a.admin_user, a.admin_email)
        if self.restore:
            who = "the accounts of the backup (administrator %s)" % a.admin_user
        items = [("Website", ["https://%s" % a.web_name], web),
                 ("Cloudflare", cloudflare, proxy),
                 ("Dongles", ["%s, ports %d and %d" % (a.dongle_name, a.broker_port, a.enrol_port)],
                  self.changeable(4, self.dongle)),
                 ("Certificate", [self.certificate_text()], self.changeable(6, self.certificate)),
                 ("Sign-in", [who], admin)]
        if self.options.reply_text is not None:
            items.append(("Server name", [a.reply_text], given))
        if a.spare_key:
            items.append(("Spare key", ["given"], given))
        if a.proxy_ca:
            items.append(("Origin pulls", ["only Cloudflare's client certificate gets the website"], given))
        items.append(("Firewall", self.firewall_lines(plan),
                      "The firewall follows from the answers above: change one of those."))
        return items

    def confirm(self):
        """Shows the numbered summary until the person confirms it. A fresh run needs a `y`; a resumed one goes on
        with Enter while the firewall changes are those confirmed before."""
        a = self.a
        approved_before = self.resumed or bool(a.firewall_approved)
        while True:
            plan = self.plan()
            lines = sorted(" ".join(command.argv) for command in plan)
            covered = approved_before and set(lines) <= set(a.firewall_approved)
            items = self.items(plan)
            self.io.say("")
            self.io.say("Ready to install:")
            for number, (label, text, _) in enumerate(items, 1):
                self.io.say("  %d  %-13s %s" % (number, label, text[0]))
                for more in text[1:]:
                    self.io.say("  %s%s" % (" " * 17, more))
            answer = clean(self.io.ask(RESUME_PROMPT if covered else FRESH_PROMPT)).lower()
            if answer in ("y", "yes") or (covered and not answer):
                if not covered:
                    a.firewall_approved = lines
                self.keep(firewall_approved=a.firewall_approved)
                return
            if answer in ("", "n", "no"):
                kept = " Your answers are kept for the next run." if self.draft else ""
                raise Stop("nothing was changed.%s" % kept)
            if not answer.isdigit() or not 1 <= int(answer) <= len(items):
                self.io.warn("Type a number from 1 to %d%s." % (len(items), "" if covered else ", or y"))
                continue
            change = items[int(answer) - 1][2]
            if callable(change):
                change()
            else:
                self.io.warn(change)


def ask(io, runner, survey, from_value, root="/", options=None):
    """Every question of a first install, then the summary. Returns the Answers."""
    options = options or Options()
    a = Answers(from_value=from_value or "", ssh_ports=list(survey.ssh_ports))
    ssh_guard(runner, a, survey)
    a.reply_text = survey.quiet_reply if survey.quiet_reply and reply_text_ok(survey.quiet_reply) else "web"
    for name, value in options.fields().items():
        setattr(a, name, value)
    for port in (a.broker_port, a.enrol_port):
        if port in a.ssh_ports:
            raise Stop("port %d is used by SSH here: run again with --ports <broker>,<sign-up>. Nothing was changed."
                       % port)
    draft = Draft(root)
    held = dict(draft.values)
    setup = Setup(io, runner, a, survey, root=root, options=options, draft=draft)
    start_screen(io, (a.broker_port, a.enrol_port))
    if held:
        io.say("")
        io.say("Your answers from the last run are filled in.")
    if not held.get("web_name"):
        heading(io, 1, "Website name",
                "The name people type in a browser to reach this server. Example: control.example.com")
    setup.set_web(*setup.look_at_web(held.get("web_name", "")))
    setup.plan()                        # a 443 rule that stops the run stops it before the other questions
    if not held.get("dongle_name"):
        heading(io, 2, "Dongle name")
    setup.dongle(held.get("dongle_name", ""))
    if not (held.get("cert_from") and setup.certificate_from_draft()):
        heading(io, 3, "Website certificate",
                "The certificate is what lets browsers connect to your website over HTTPS without a warning.")
        setup.certificate()
    user = held.get("admin_user", "")
    address = held.get("admin_email", "") or a.le_email
    heading(io, 4, "Your sign-in", "This is the administrator of the website. Example: user name "
            "owner, e-mail address owner@example.com")
    a.admin_user, a.admin_email, a.admin_password = ask_admin(io, user, address, keep=setup.keep)
    setup.keep(admin_user=a.admin_user, admin_email=a.admin_email)
    if survey.db_needs_login:
        a.db_admin = ask_db_login(io, runner)
    # A run that was confirmed and then stopped before step 1 goes on with Enter.
    a.firewall_approved = list(held.get("firewall_approved") or [])
    setup.confirm()
    return a


if __name__ == "__main__":
    sys.exit("run server/setup/install")
