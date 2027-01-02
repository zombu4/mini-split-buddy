# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Passwords, sign-in names, browser sessions and app tokens. Only hashes of tokens are stored."""
import asyncio
import contextlib
import hashlib
import hmac
import re
import secrets
import time

import argon2

from msbweb import data, limits

# argon2id with the library's defaults. The installer makes the administrator's hash with hash_password() too.
_HASHER = argon2.PasswordHasher()

SESSION_IDLE = 12 * 3600
SESSION_LIFE = 30 * 86400
TOKEN_IDLE = 90 * 86400
TOKEN_LIFE = 365 * 86400

_USERNAME = re.compile(r"[A-Za-z0-9._-]{3,32}")
_EMAIL = re.compile(r"[^@\s\x00-\x1f\x7f]{1,64}@[^@\s\x00-\x1f\x7f]+\.[^@\s\x00-\x1f\x7f]+")


def hash_password(password):
    return _HASHER.hash(password)


def verify_password(stored, password):
    try:
        return _HASHER.verify(stored, password)
    except (argon2.exceptions.VerificationError, argon2.exceptions.InvalidHashError):
        return False


# Hashing takes much memory and time: it runs in a thread, at most two at once (design 9.5).
_slots = None
_slots_loop = None


def _hash_slots():
    global _slots, _slots_loop
    loop = asyncio.get_running_loop()
    if _slots_loop is not loop:
        _slots, _slots_loop = asyncio.Semaphore(limits.LIMITS["hashing_at_once"][1]), loop
    return _slots


async def hash_password_async(password):
    async with _hash_slots():
        return await asyncio.to_thread(hash_password, password)


async def verify_password_async(stored, password):
    async with _hash_slots():
        return await asyncio.to_thread(verify_password, stored, password)


def new_token():
    """A random token as 64 hex characters, and the hash that is stored for it."""
    token = secrets.token_hex(32)
    return token, token_hash(token)


def token_hash(token):
    return hashlib.sha256(token.encode("utf-8")).digest()


def valid_username(value):
    return isinstance(value, str) and _USERNAME.fullmatch(value) is not None


def valid_password(value):
    return isinstance(value, str) and 12 <= len(value) <= 128


def normal_email(value):
    """Trimmed and lower case: a phone keyboard that capitalises must still find the account."""
    return value.strip().lower()


def valid_email(value):
    return isinstance(value, str) and len(value) <= 254 and _EMAIL.fullmatch(value) is not None


@contextlib.asynccontextmanager
async def issuing(db, account_id, password_hash, totp_secret=None, second_factor=True):
    """A transaction that holds the account's row, for handing out a session or an app token: a change or reset of the
    password takes the same row, so it comes wholly before (nothing is handed out) or wholly after (what was handed
    out ends with the rest). Gives None where the account is not as it was when the password was verified.
    second_factor False: the second factor's secret is not compared."""
    async with db.transaction() as tx:
        row = await tx.fetchone("SELECT password_hash, totp_secret, disabled, deleting FROM accounts "
                                "WHERE id = %s FOR UPDATE", (account_id,))
        same = bool(row) and row["password_hash"] == password_hash and not row["disabled"] and not row["deleting"] \
            and (not second_factor or row["totp_secret"] == totp_secret)
        yield tx if same else None


def csrf_for(cookie):
    """The CSRF token of a session. It is derived from the cookie, so it can be told again without being stored."""
    return hmac.new(cookie.encode("utf-8"), b"msb-csrf", hashlib.sha256).hexdigest()


async def create_session(db, account_id, now=None):
    """Returns (cookie value, CSRF token)."""
    now = int(time.time() if now is None else now)
    cookie, stored = new_token()
    csrf = csrf_for(cookie)
    await db.execute("INSERT INTO sessions (token_hash, account_id, csrf_hash, created, last_used) "
                     "VALUES (%s, %s, %s, %s, %s)", (stored, account_id, token_hash(csrf), now, now))
    return cookie, csrf


async def session_from_cookie(db, cookie, now=None):
    """{"account_id", "csrf", "token_hash"} of a session that is still good, else None. Marks it used."""
    now = int(time.time() if now is None else now)
    if not cookie:
        return None
    stored = token_hash(cookie)
    row = await db.fetchone(
        "SELECT s.account_id, s.created, s.last_used FROM sessions s JOIN accounts a ON a.id = s.account_id "
        "WHERE s.token_hash = %s AND NOT a.disabled AND NOT a.deleting", (stored,))
    if not row:
        return None
    if now - row["last_used"] >= SESSION_IDLE or now - row["created"] >= SESSION_LIFE:
        await db.execute("DELETE FROM sessions WHERE token_hash = %s", (stored,))
        return None
    await db.execute("UPDATE sessions SET last_used = %s WHERE token_hash = %s", (now, stored))
    return {"account_id": row["account_id"], "csrf": csrf_for(cookie), "token_hash": stored}


def csrf_matches(session, sent):
    return isinstance(sent, str) and hmac.compare_digest(session["csrf"].encode(), sent.encode("utf-8", "replace"))


async def end_session(db, cookie):
    await db.execute("DELETE FROM sessions WHERE token_hash = %s", (token_hash(cookie),))
    await data.delete_push_of_credential(db, token_hash(cookie))


async def create_app_token(db, account_id, name, now=None):
    now = int(time.time() if now is None else now)
    token, stored = new_token()
    await db.execute("INSERT INTO app_tokens (account_id, token_hash, name, created, last_used) "
                     "VALUES (%s, %s, %s, %s, %s)", (account_id, stored, name[:64], now, now))
    return token


async def account_from_bearer(db, token, now=None):
    """{"account_id", "token_id", "token_hash"} of an app token that is still good, else None. Marks it used."""
    now = int(time.time() if now is None else now)
    if not token:
        return None
    stored = token_hash(token)
    row = await db.fetchone(
        "SELECT t.id, t.account_id, t.created, t.last_used FROM app_tokens t JOIN accounts a ON a.id = t.account_id "
        "WHERE t.token_hash = %s AND NOT a.disabled AND NOT a.deleting", (stored,))
    if not row:
        return None
    if now - row["last_used"] >= TOKEN_IDLE or now - row["created"] >= TOKEN_LIFE:
        await db.execute("DELETE FROM app_tokens WHERE id = %s", (row["id"],))
        return None
    await db.execute("UPDATE app_tokens SET last_used = %s WHERE id = %s", (now, row["id"]))
    return {"account_id": row["account_id"], "token_id": row["id"], "token_hash": stored}


async def end_sessions_and_tokens(db, account_id):
    await db.execute("DELETE FROM sessions WHERE account_id = %s", (account_id,))
    await db.execute("DELETE FROM app_tokens WHERE account_id = %s", (account_id,))
    await db.execute("DELETE FROM push_subscriptions WHERE account_id = %s", (account_id,))


async def end_credential(db, who):
    """Ends the one session or app token a request came with."""
    table = "sessions" if who["kind"] == "session" else "app_tokens"
    await db.execute(f"DELETE FROM {table} WHERE token_hash = %s", (who["token_hash"],))
    await data.delete_push_of_credential(db, who["token_hash"])


async def credential_alive(db, kind, stored, now=None):
    """Whether the session or app token is still good, by the conditions of session_from_cookie and
    account_from_bearer. Marks nothing used: an open socket does not keep a session alive."""
    now = int(time.time() if now is None else now)
    table, idle, life = (("sessions", SESSION_IDLE, SESSION_LIFE) if kind == "session"
                         else ("app_tokens", TOKEN_IDLE, TOKEN_LIFE))
    row = await db.fetchone(
        f"SELECT t.created, t.last_used FROM {table} t JOIN accounts a ON a.id = t.account_id "
        "WHERE t.token_hash = %s AND NOT a.disabled AND NOT a.deleting", (stored,))
    return bool(row) and now - row["last_used"] < idle and now - row["created"] < life


async def purge(db, now=None):
    """Removes what has run out: the hourly task."""
    now = int(time.time() if now is None else now)
    await db.execute("DELETE FROM sessions WHERE last_used <= %s OR created <= %s",
                     (now - SESSION_IDLE, now - SESSION_LIFE))
    await db.execute("DELETE FROM app_tokens WHERE last_used <= %s OR created <= %s",
                     (now - TOKEN_IDLE, now - TOKEN_LIFE))
    await db.execute("DELETE FROM mail_tokens WHERE expiry <= %s", (now,))
    await db.execute("DELETE FROM refused_signins WHERE at <= %s", (now - 7 * 86400,))
    await db.execute("DELETE FROM audit WHERE time <= %s", (now - 365 * 86400,))
    await db.execute("DELETE FROM signup_log WHERE at <= %s", (now - 86400,))
    await db.execute("DELETE FROM user_notices WHERE at <= %s", (now - data.NOTICE_DAYS * data.DAY,))
    # Push subscriptions stay: one whose sign-in ran out is not sent to, and a visit after signing in renews it.
    # A notice that could not be delivered for as long as notices are kept is given up.
    await db.execute("DELETE FROM notice_outbox WHERE at <= %s", (now - data.NOTICE_DAYS * data.DAY,))
