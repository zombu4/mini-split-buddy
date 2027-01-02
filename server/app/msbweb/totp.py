# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The administrator's second factor: time based one time codes (RFC 6238: SHA-1, 6 digits, 30 seconds) and the
recovery codes that stand in for a lost authenticator. Standard library only."""
import base64
import hashlib
import hmac
import secrets
import struct
import urllib.parse

PERIOD = 30
DIGITS = 6
RECOVERY_CODES = 10
ISSUER = "Mini Split Buddy"


def new_secret():
    return secrets.token_bytes(20)


def text_of(secret):
    """The base32 text an authenticator takes."""
    return base64.b32encode(secret).decode("ascii").rstrip("=")


def link(secret, user):
    """The otpauth:// link of the secret."""
    issuer = urllib.parse.quote(ISSUER)
    return "otpauth://totp/%s:%s?secret=%s&issuer=%s&algorithm=SHA1&digits=%d&period=%d" % (
        issuer, urllib.parse.quote(user), text_of(secret), issuer, DIGITS, PERIOD)


def code(secret, step, digits=DIGITS):
    """The code of one time step (RFC 4226 over the step number)."""
    digest = hmac.new(secret, struct.pack(">Q", step), hashlib.sha1).digest()
    offset = digest[-1] & 0x0F
    value = struct.unpack(">I", digest[offset:offset + 4])[0] & 0x7FFFFFFF
    return "%0*d" % (digits, value % 10 ** digits)


def is_code(text):
    """Whether the text has the form of a time based code (a recovery code is longer)."""
    return len(text) == DIGITS and text.isascii() and text.isdigit()


def _plain(text):
    return "".join(text.split()).replace("-", "").upper()


def is_recovery_code(text):
    """Whether the text has the form of a recovery code, typed with any spaces, hyphens and case."""
    plain = _plain(text)
    return len(plain) == 16 and all(c in "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567" for c in plain)


def match(secret, text, now):
    """The time step, one before to one after the present one, whose code the text is; None if it is none of them."""
    if not is_code(text):
        return None
    present = int(now) // PERIOD
    for step in (present - 1, present, present + 1):
        if hmac.compare_digest(code(secret, step), text):
            return step
    return None


def new_recovery_codes():
    """Codes of 80 random bits, as 16 base32 characters."""
    return [base64.b32encode(secrets.token_bytes(10)).decode("ascii") for _ in range(RECOVERY_CODES)]


def recovery_hash(text):
    """What is stored for a recovery code; spaces, hyphens and the case of the typed text do not matter."""
    return hashlib.sha256(_plain(text).encode("utf-8", "replace")).digest()
