# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Settings of the web app, read from /etc/msb-cloud/web.env (KEY=value, one per line; # starts a comment line)."""
from dataclasses import dataclass

# The keys every web.env holds, and the ones that make up a mail account (all of them or none).
REQUIRED = ("DB_PASSWORD", "BROKER_PASSWORD", "WEB_NAME", "CONNECTION_LINE", "REPLY_TEXT")
MAIL_KEYS = ("MAIL_HOST", "MAIL_PORT", "MAIL_SECURITY", "MAIL_USER", "MAIL_PASSWORD", "MAIL_SENDER")


@dataclass
class Mail:
    host: str
    port: int
    security: str  # "starttls" or "tls"
    user: str
    password: str
    sender: str


@dataclass
class Settings:
    db_password: str
    broker_password: str
    web_name: str
    connection_line: str
    reply_text: str
    mail: Mail | None = None
    # Fixed places of an installed server; web.env may name others (the tests do).
    db_user: str = "msb"
    db_name: str = "msb"
    db_socket: str = "/run/mysqld/mysqld.sock"
    broker_host: str = "127.0.0.1"
    broker_port: int = 1883
    broker_ca: str = "/etc/mosquitto/msb/dongle.crt"
    notices: str = "/var/lib/msb-cloud/notices.json"
    web_root: str = "/opt/msb-cloud/current/web"
    setup_check: str = "/run/msb-web/setup-check"
    maintenance: str = "/run/msb-maintenance"     # there while an upgrade is being checked (msbsetup.upgrade)


def parse(text):
    """web.env as a dict. A value is everything after the first "=", taken as it stands."""
    values = {}
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        key, sep, value = line.partition("=")
        if not sep or not key.strip():
            raise ValueError(f"line {number}: not KEY=value")
        values[key.strip()] = value
    return values


def from_values(values):
    missing = [k for k in REQUIRED if not values.get(k)]
    if missing:
        raise ValueError("web.env lacks " + ", ".join(missing))
    mail = None
    given = [k for k in MAIL_KEYS if k in values]
    if given:
        if len(given) != len(MAIL_KEYS):
            raise ValueError("web.env holds only part of the mail account")
        if values["MAIL_SECURITY"] not in ("starttls", "tls"):
            raise ValueError("MAIL_SECURITY must be starttls or tls")
        mail = Mail(values["MAIL_HOST"], int(values["MAIL_PORT"]), values["MAIL_SECURITY"],
                    values["MAIL_USER"], values["MAIL_PASSWORD"], values["MAIL_SENDER"])
    settings = Settings(*(values[k] for k in REQUIRED), mail=mail)
    for key, name, kind in (("DB_USER", "db_user", str), ("DB_NAME", "db_name", str),
                            ("DB_SOCKET", "db_socket", str), ("BROKER_HOST", "broker_host", str),
                            ("BROKER_PORT", "broker_port", int), ("BROKER_CA", "broker_ca", str),
                            ("NOTICES", "notices", str), ("WEB_ROOT", "web_root", str),
                            ("SETUP_CHECK", "setup_check", str), ("MAINTENANCE", "maintenance", str)):
        if key in values:
            setattr(settings, name, kind(values[key]))
    return settings


def load(path):
    with open(path, encoding="utf-8") as handle:
        return from_values(parse(handle.read()))
