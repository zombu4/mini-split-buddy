# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The HTTP interface under /api/v1/ that pages and apps use, enrolment, the setup check and the pages' files.

Design 9.5 and 9.6. No reply names the software behind it; unknown paths answer the server's reply text.
"""
import asyncio
import hashlib
import hmac
import json
import logging
import pathlib
import re
import secrets
import time

from aiohttp import WSMsgType, web

from msbweb import claims as claimsmod, data, limits, mail, notices, security, totp
from msbweb.broker import BrokerError
from msbweb.db import Unavailable

log = logging.getLogger("msbweb.api")

APP = web.AppKey("msb", object)
COOKIE = "__Host-msb"
# What tells a browser that has signed in to an account before: up to DEVICE_ENTRIES "nonce.mac" joined by "~", one
# for each account, the mac keyed by that account's password hash. Nothing is stored; a new password voids it.
DEVICE_COOKIE = "__Host-msbd"
DEVICE_LIFE = 365 * 86400
DEVICE_ENTRIES = 4
_DEVICE = re.compile(r"[0-9a-f]{32}\.[0-9a-f]{64}")
CHANGING = ("POST", "PUT", "PATCH", "DELETE")
ADMIN_PREFIX = "/api/v1/admin/"
CSP = "default-src 'self'; base-uri 'none'; frame-ancestors 'none'; form-action 'self'"

PAGES = ("index.html", "signup.html", "signin.html", "reset.html", "dongles.html", "dongle.html", "account.html",
         "automations.html")
ASSETS = ("tokens.css", "app.css", "api.js", "signup.js", "signin.js", "reset.js", "dongles.js", "dongle.js",
          "account.js", "temp.js", "icons.svg", "automations.js", "push.js", "sw.js",
          "manifest.webmanifest", "app-icon.svg", "app-icon.png")
TYPES = {".html": "text/html", ".css": "text/css", ".js": "text/javascript", ".svg": "image/svg+xml",
         ".webmanifest": "application/manifest+json", ".png": "image/png"}

_CHECK = re.compile(r"[0-9A-Za-z]{16,64}")
_REF = re.compile(r"[0-9a-f]{16}")


def error(status, text):
    return web.json_response({"error": text}, status=status)


def ok(**more):
    return web.json_response({"ok": True, **more})


def reply(services, status):
    """The plain reply text, for what is not an existing API route (design 4.2)."""
    return web.Response(status=status, text=services.settings.reply_text, content_type="text/plain")


def address(request):
    """The visitor's address, only from the header nginx sets itself."""
    return request.headers.get("X-MSB-Client", "unknown")


async def body_object(request):
    """The request's JSON object; raises 400 for anything else and 413 for more than 16 KB."""
    raw = await request.read()
    try:
        value = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, ValueError, RecursionError):
        value = None
    if not isinstance(value, dict):
        raise web.HTTPBadRequest(text=json.dumps({"error": "not a JSON object"}), content_type="application/json")
    return value


# ---------------------------------------------------------------- who is asking

async def identify(request):
    """Sets request["who"]: {"account_id", "kind": "session" or "token", ...} or None.

    A request with "Authorization: Bearer" ignores cookies: a browser never adds that header by itself.
    """
    services = request.app[APP]
    header = request.headers.get("Authorization", "")
    who = None
    if header:
        scheme, _, token = header.partition(" ")
        if scheme.lower() == "bearer":
            who = await security.account_from_bearer(services.db, token.strip())
            if who:
                who["kind"] = "token"
    else:
        who = await security.session_from_cookie(services.db, request.cookies.get(COOKIE))
        if who:
            who["kind"] = "session"
    request["who"] = who
    return who


def same_origin(request):
    return request.headers.get("Origin") == f"https://{request.app[APP].settings.web_name}"


def check_change(request):
    """The rules every request that changes something must pass. Returns a refusal or None."""
    if request.content_type != "application/json" or "Content-Type" not in request.headers:
        return error(415, "send application/json")
    if request.headers.get("Authorization", "")[:7].lower() == "bearer ":
        return None
    if not same_origin(request):
        return error(403, "request from another site")
    who = request.get("who")
    # Signing in acts on no existing session: it makes a new one. A page that still holds an older cookie (a second
    # tab, the back button) must not be refused for a token it never got; same origin above still holds.
    starts_session = request.method == "POST" and (request.path == "/api/v1/session" or (
        request.path.startswith("/api/v1/claims/") and request.path.endswith("/session")))
    if who and who["kind"] == "session" and not starts_session \
            and not security.csrf_matches(who, request.headers.get("X-CSRF-Token")):
        return error(403, "the page is out of date, reload it")
    return None


def signed_in(handler):
    async def wrapped(request):
        if not request["who"]:
            return error(401, "sign in first")
        return await handler(request)
    return wrapped


@web.middleware
async def guard(request, handler):
    """Identity, limits and the rules for changes for the API; plain reply text for everything unknown."""
    services = request.app[APP]
    path = request.path
    try:
        # Behind the web server (X-MSB-Client) nothing is taken while an upgrade is being checked; the installer
        # asks over the socket.
        if "X-MSB-Client" in request.headers and services.maintenance():
            response = error(503, "the server is being upgraded, try again in a few minutes")
        elif path.startswith("/api/") and request.match_info.http_exception is None:
            who = await identify(request)
            if who and not services.api_limit.allow(who["token_hash"], time.monotonic()):
                response = error(429, "too many requests, wait a moment")
            else:
                # The administrator's routes check for themselves, after the identity: to everybody else they do
                # not exist.
                refusal = None
                if request.method in CHANGING and not path.startswith(ADMIN_PREFIX):
                    refusal = check_change(request)
                response = refusal or await handler(request)
        else:
            response = await handler(request)
    except web.HTTPRequestEntityTooLarge:
        response = error(413, "request too large") if path.startswith("/api/") else reply(services, 413)
    except (web.HTTPNotFound, web.HTTPMethodNotAllowed) as refused:
        # A wrong method on an administrator's route must look like no route at all.
        status = 404 if path.startswith(ADMIN_PREFIX) else refused.status
        response = reply(services, status)
    except web.HTTPException:
        raise
    except (BrokerError, *Unavailable) as failure:
        log.warning("%s not answered: %s", request.method, failure.__class__.__name__)
        response = error(503, "the server is not ready, try again")
    except Exception:
        log.exception("a request failed")
        response = reply(services, 500)
    return response


async def finish_headers(request, response):
    """On every reply, also the socket's upgrade: nothing cached, no software named."""
    response.headers.pop("Server", None)
    response.headers["Cache-Control"] = "no-store"
    response.headers["X-Content-Type-Options"] = "nosniff"
    response.headers["Referrer-Policy"] = "no-referrer"
    response.headers["Content-Security-Policy"] = CSP


# ---------------------------------------------------------------- session

async def session_document(services, who, cookie=None):
    """The reply of GET session (design 9.6)."""
    document = {"user": None, "reset_available": services.mailer.available,
                "signup_open": await data.signup_open(services.db)}
    if not who:
        return document
    account = await data.account(services.db, who["account_id"])
    document["user"] = account["username"]
    document["account"] = who["account_id"]    # never given to another account: a page binds what it sends to it
    document["unit"] = account["temp_unit"]
    if who["kind"] == "session":
        document["csrf"] = who["csrf"]
        if account["is_admin"]:
            document["admin"] = True
            document["notices"] = notices.read(services.settings.notices)
            filled = await data.wrong_codes_filled(services.db, who["account_id"], int(time.time()))
            if filled:
                document["notices"].append({
                    "id": "second-factor-guessing", "since": filled,
                    "text": "Wrong second-factor codes reached the day's limit: somebody may have your password. "
                            "Change it."})
    return document


async def get_session(request):
    return web.json_response(await session_document(request.app[APP], request["who"]))


async def second_factor(db, account_id, secret, last_step, code):
    """Whether the code is a time code not used before or an unused recovery code; either is used up by this."""
    if totp.is_code(code):
        step = totp.match(secret, code, time.time())
        if step is None or (last_step is not None and step <= last_step):
            return False
        return await db.execute("UPDATE accounts SET totp_last_step = %s WHERE id = %s AND "
                                "(totp_last_step IS NULL OR totp_last_step < %s)", (step, account_id, step)) == 1
    return await db.execute("DELETE FROM recovery_codes WHERE account_id = %s AND code_hash = %s",
                            (account_id, totp.recovery_hash(code))) == 1


TOO_MANY_CODES = "too many wrong codes, try again later or use a recovery code"


async def try_second_factor(services, account_id, secret, last_step, code):
    """"good", "wrong" or "limited". Time codes are counted twice: in memory over 15 minutes and in the database over a
    day, which a restart does not empty. A recovery code (80 random bits) passes both, so that somebody who fills them
    cannot keep the owner out."""
    if totp.is_recovery_code(code):
        return "good" if await second_factor(services.db, account_id, secret, last_step, code) else "wrong"
    now = time.monotonic()
    # Full and add with no await between: requests in flight together cannot overrun the short limit.
    if services.second_factor.full(account_id, now):
        return "limited"
    services.second_factor.add(account_id, now)
    # One at a time, so that the day's count is exact.
    async with services.second_factor_lock:
        clock = int(time.time())
        if await data.wrong_codes_today(services.db, account_id, clock) >= limits.number("second_factor_day"):
            return "limited"
        if not await second_factor(services.db, account_id, secret, last_step, code):
            if await data.count_wrong_code(services.db, account_id, clock) == limits.number("second_factor_day"):
                log.warning("second factor: the day's limit of wrong codes is reached")
            return "wrong"
    services.second_factor.remove(account_id, now)
    return "good"


def device_entries(request):
    entries = request.cookies.get(DEVICE_COOKIE, "")[:1024].split("~")
    return [entry for entry in entries if _DEVICE.fullmatch(entry)][:DEVICE_ENTRIES]


def device_mac(password_hash, nonce):
    return hmac.new(password_hash.encode("utf-8"), ("msbd1" + nonce).encode("ascii"), hashlib.sha256).hexdigest()


def device_of(request, password_hash):
    """The nonce of this account's device cookie, or None."""
    for entry in device_entries(request):
        nonce, mac = entry.split(".")
        if hmac.compare_digest(device_mac(password_hash, nonce), mac):
            return nonce
    return None


def set_device(request, response, account_id, password_hash, former_hash=None):
    """This browser and its address are known to the account from now. The account's earlier entry is replaced."""
    services = request.app[APP]
    nonce = secrets.token_hex(16)
    hashes = [h for h in (password_hash, former_hash) if h]
    others = [entry for entry in device_entries(request)
              if not any(hmac.compare_digest(device_mac(h, entry.split(".")[0]), entry.split(".")[1])
                         for h in hashes)]
    value = "~".join([f"{nonce}.{device_mac(password_hash, nonce)}", *others][:DEVICE_ENTRIES])
    response.set_cookie(DEVICE_COOKIE, value, max_age=DEVICE_LIFE, path="/", secure=True, httponly=True,
                        samesite="Strict")
    client = limits.client_key(address(request))
    if client != "unknown":
        services.known_address.add((account_id, client), time.monotonic())


async def post_session(request):
    """Sign in with the user name or the e-mail address. "app" asks for a token instead of a cookie. An account with
    a second factor also gives "code"."""
    services = request.app[APP]
    body = await body_object(request)
    user, password, app, code = body.get("user"), body.get("password"), body.get("app"), body.get("code")
    if not (isinstance(user, str) and isinstance(password, str) and len(user) <= 254 and len(password) <= 128):
        return error(400, "user name and password are needed")
    if code is not None and not (isinstance(code, str) and len(code) <= 32):
        return error(400, "that is not a code")
    name = user.strip().lower()
    client = limits.client_key(address(request))
    now = time.monotonic()
    if services.signin_address.full(client, now) or services.signin_account.full((name, client), now):
        return error(429, "too many failed sign-ins, try again in a few minutes")
    # Counted before the first await, so that requests in flight together cannot all pass the check above. A sign-in
    # that turns out good gives its place back.
    services.signin_address.add(client, now)
    services.signin_account.add((name, client), now)

    def give_back():
        services.signin_address.remove(client, now)
        services.signin_account.remove((name, client), now)

    column = "email" if "@" in name else "username"   # a user name cannot hold "@"
    row = await services.db.fetchone(
        f"SELECT id, password_hash, disabled, deleting FROM accounts WHERE {column} = %s", (name,))

    # A device the account knows is not slowed down: its cookie, an address that has signed in to the account, or a
    # recovery code that is still unused (looked up here, used up only by a sign-in that turns out good).
    nonce, known = None, False
    if row:
        nonce = device_of(request, row["password_hash"])
        if nonce and services.device_wrong.full(nonce, time.monotonic()):
            nonce = None
        known = bool(nonce) or services.known_address.has((row["id"], client), time.monotonic())
        if not known and code and totp.is_recovery_code(code):
            known = await services.db.fetchone(
                "SELECT 1 AS unused FROM recovery_codes WHERE account_id = %s AND code_hash = %s",
                (row["id"], totp.recovery_hash(code))) is not None
    # Everybody else shares the account's delay. No await from here to the hash, which the ticket is taken for.
    ticket, stamp = None, time.monotonic()
    if not known:
        ticket, wait = services.slowdown.enter(row["id"] if row else name, row is not None,
                                               limits.network_prefix(address(request)), stamp)
        if ticket is None:
            give_back()
            response = error(429, f"wait {wait} seconds and try again")
            response.headers["Retry-After"] = str(wait)
            return response
    if nonce:
        services.device_wrong.add(nonce, stamp)

    def right():
        if ticket:
            ticket.release()
        if nonce:
            services.device_wrong.remove(nonce, stamp)

    async def refused(text):
        if ticket and ticket.wrong(time.monotonic()):
            log.warning("sign-in: wrong passwords for one account have reached the longest delay")
        await services.db.execute("INSERT INTO refused_signins (at, address) VALUES (%s, %s)",
                                  (int(time.time()), address(request)[:45]))
        return error(401, text)

    try:
        # An unknown name costs the same time as a wrong password.
        good = await security.verify_password_async(row["password_hash"] if row else services.dummy_hash, password)
        if not (good and row and not row["disabled"] and not row["deleting"]):
            return await refused("wrong user name or password")
        secret, last_step = await data.totp(services.db, row["id"])
        if secret is not None:
            if not code:
                give_back()
                right()
                return error(401, "code_needed")
            # Per account as well: many addresses cannot share out the guessing.
            outcome = await try_second_factor(services, row["id"], secret, last_step, code)
            if outcome == "limited":
                right()   # the code was not looked at
                return error(429, TOO_MANY_CODES)
            if outcome == "wrong":
                return await refused("wrong code")
        give_back()
        right()
        if known:
            # The owner has been here: a guesser's delay does not stay on the account.
            services.slowdown.forgive(row["id"])
    finally:
        if ticket:
            ticket.release()   # a request that failed on the way; nothing after wrong() or release()
    await services.db.execute("UPDATE accounts SET last_signin = %s WHERE id = %s", (int(time.time()), row["id"]))
    if app is not None and not (isinstance(app, str) and 0 < len(app) <= 64 and app.isprintable()):
        return error(400, "bad app name")
    # Verified above outside any transaction (the hash is costly): handed out only if the account is still so.
    async with security.issuing(services.db, row["id"], row["password_hash"], secret) as tx:
        if tx is None:
            return error(401, "wrong user name or password")
        if app is not None:
            token = await security.create_app_token(tx, row["id"], app)
        else:
            cookie, _ = await security.create_session(tx, row["id"])
    if app is not None:
        account = await data.account(services.db, row["id"])
        response = web.json_response({"user": account["username"], "token": token})
    else:
        session = await security.session_from_cookie(services.db, cookie)
        if not session:
            return error(401, "sign in first")
        response = web.json_response(await session_document(services, {**session, "kind": "session"}))
        set_cookie(response, cookie)
    set_device(request, response, row["id"], row["password_hash"])
    return response


def set_cookie(response, cookie):
    response.set_cookie(COOKIE, cookie, max_age=security.SESSION_LIFE, path="/", secure=True, httponly=True,
                        samesite="Strict")


async def delete_session(request):
    services, who = request.app[APP], request["who"]
    if who and who["kind"] == "session":
        await security.end_session(services.db, request.cookies[COOKIE])
    elif who:
        await data.delete_token(services.db, who["account_id"], who["token_id"])
        await data.delete_push_of_credential(services.db, who["token_hash"])
    if who:
        services.claims.end_for_credential(who["token_hash"])
        await services.hub.close_credential(who["token_hash"])
    response = ok()
    response.del_cookie(COOKIE, path="/", secure=True, httponly=True, samesite="Strict")
    return response


# ---------------------------------------------------------------- claims

async def post_claims(request):
    """A new link line: sign-up (with "user") or "Add a dongle" (signed in)."""
    services, who = request.app[APP], request["who"]
    body = await body_object(request)
    signup = "user" in body
    if not signup and not who:
        return error(401, "sign in first")
    client = limits.client_key(address(request))
    if signup:
        # Before the hash: a closed server does no costly work for anybody.
        if not await data.signup_open(services.db):
            return error(403, claimsmod.CLOSED)
        user, email, password = body.get("user"), body.get("email"), body.get("password")
        if not security.valid_username(user):
            return error(400, "user name: 3 to 32 letters, digits, . _ -")
        if not isinstance(email, str) or not security.valid_email(security.normal_email(email)):
            return error(400, "that is not an e-mail address")
        if not security.valid_password(password):
            return error(400, "password: 12 to 128 characters")
    allowed = services.signup_address if signup else services.add_address
    if not allowed.allow(client, time.monotonic()):
        return error(429, "too many tries, wait a few minutes")
    try:
        if signup:
            hashed = await security.hash_password_async(password)
            ref, token = await services.claims.add_signup(user, security.normal_email(email), hashed, client,
                                                          limits.network_prefix(address(request)))
        else:
            ref, token = await services.claims.add_dongle(who["account_id"], who["token_hash"])
    except claimsmod.Refused as refused:
        return error(refused.http_status, refused.text)
    # The token is in this reply's body alone: never in an address or a log.
    return web.json_response({"ref": ref, "line": claimsmod.link_line(services.settings.connection_line, token)})


async def get_claim(request):
    services, who = request.app[APP], request["who"]
    claim = services.claims.claim(request.match_info["ref"])
    # A claim of "Add a dongle" is its account's alone; a sign-up claim is known only to who holds its reference.
    if claim is None or (claim.account_id is not None and (not who or who["account_id"] != claim.account_id)):
        return error(404, "not found")
    answer = {"state": claim.state, "text": claim.text}
    if claim.state == "done" and claim.account_id is not None:
        # Which dongle linked; its name is "" until the dongle has said it.
        row = await data.dongle(services.db, claim.account_id, claim.dongle)
        answer["dongle"], answer["name"] = claim.dongle, row.name if row else ""
    return web.json_response(answer)


async def delete_claim(request):
    """"Start again" of the sign-up page. The reference is the authority; "Add a dongle" replaces its line itself."""
    try:
        cancelled = request.app[APP].claims.cancel(request.match_info["ref"])
    except claimsmod.Refused as refused:
        return error(refused.http_status, refused.text)
    return ok() if cancelled else error(404, "not found")


async def post_claim_session(request):
    """Signs the sign-up page in, once, when its dongle has linked and so made the account."""
    services = request.app[APP]
    claim = services.claims.claim(request.match_info["ref"])
    if claim is None or claim.created_account is None or claim.signed_in:
        return error(404, "not found")
    claim.signed_in = True
    # Only while the account still has the password it was made with.
    async with security.issuing(services.db, claim.created_account, claim.created_hash, second_factor=False) as tx:
        if tx is None:
            return error(404, "not found")
        cookie, _ = await security.create_session(tx, claim.created_account)
    session = await security.session_from_cookie(services.db, cookie)
    if not session:
        return error(404, "not found")
    await services.db.execute("UPDATE accounts SET last_signin = %s WHERE id = %s",
                              (int(time.time()), claim.created_account))
    response = web.json_response(await session_document(services, {**session, "kind": "session"}))
    set_cookie(response, cookie)
    set_device(request, response, claim.created_account,
               await data.password_hash(services.db, claim.created_account))
    return response


# ---------------------------------------------------------------- reset and confirmation

async def post_reset(request):
    services = request.app[APP]
    body = await body_object(request)
    if not services.mailer.available:
        return error(503, "reset_unavailable")
    email = body.get("email")
    if not isinstance(email, str) or len(email) > 254:
        return error(400, "an e-mail address is needed")
    now = time.monotonic()
    if services.reset_address.allow(limits.client_key(address(request)), now):
        # In the background, so the answer takes as long for an address that has no account.
        services.spawn(services.accounts.request_reset(
            services.db, services.mailer, email,
            account_allows=lambda account_id: services.reset_account.allow(account_id, time.monotonic())))
    return ok()


async def post_reset_token(request):
    services = request.app[APP]
    if not services.reset_token_address.allow(limits.client_key(address(request)), time.monotonic()):
        return error(429, "too many tries, wait a few minutes")
    body = await body_object(request)
    if not security.valid_password(body.get("password")):
        return error(400, "password: 12 to 128 characters")
    account_id = await services.accounts.apply_reset(services.db, request.match_info["token"], body["password"])
    if account_id is None:
        return error(404, "this link is no longer valid")
    services.claims.end_for_account(account_id)
    await services.hub.close_for(account_id)
    # Control of the mailbox is always a way in: this browser and address are known from now, no others are, and the
    # account's delay is over.
    services.known_address.forget(account_id)
    services.slowdown.forgive(account_id)
    response = ok()
    set_device(request, response, account_id, await data.password_hash(services.db, account_id))
    return response


async def post_confirm_token(request):
    services = request.app[APP]
    if await services.accounts.apply_confirm(services.db, request.match_info["token"]) is None:
        return error(404, "this link is no longer valid")
    return ok()


@signed_in
async def post_account_confirm(request):
    services, account_id = request.app[APP], request["who"]["account_id"]
    if not services.mailer.available:
        return error(503, "this server does not send mail")
    if not services.confirm_account.allow(account_id, time.monotonic()):
        return error(429, "a confirmation was sent a few times already, try again later")
    await services.accounts.send_confirmation(services.db, services.mailer, account_id)
    return ok()


# ---------------------------------------------------------------- account

@signed_in
async def get_account(request):
    services, account_id = request.app[APP], request["who"]["account_id"]
    account = await data.account(services.db, account_id)
    more = {}
    if account["is_admin"]:
        more["totp"] = (await data.totp(services.db, account_id))[0] is not None
    return web.json_response({
        **more,
        "user": account["username"], "email": account["email"], "confirmed": account["email_confirmed"],
        "admin": account["is_admin"], "mail": services.mailer.available, "unit": account["temp_unit"],
        "pending_email": await services.accounts.pending_email(services.db, account_id)})


async def wrong_password(services, who, password):
    """Asks for the present password again. None when it is right, else the reply to give.

    Wrong tries are counted per session or app token, whose 5th ends that one alone, so that whoever took it cannot
    end the owner's own; and per account, which only stops answering."""
    account_id, credential, now = who["account_id"], who["token_hash"], time.monotonic()

    async def ended():
        await security.end_credential(services.db, who)
        services.claims.end_for_credential(credential)
        await services.hub.close_credential(credential)
        return error(401, "signed out after too many wrong passwords")

    if services.password_account.full(account_id, now):
        return error(429, "too many wrong passwords, try again in a few minutes")
    if services.password_credential.full(credential, now):
        return await ended()
    # Counted before the hash, with no await between: requests in flight together cannot overrun the limit.
    services.password_account.add(account_id, now)
    services.password_credential.add(credential, now)
    if isinstance(password, str) and len(password) <= 128 and await security.verify_password_async(
            await data.password_hash(services.db, account_id), password):
        services.password_account.remove(account_id, now)
        services.password_credential.clear(credential)
        return None
    if services.password_credential.full(credential, now):
        return await ended()
    return error(403, "wrong password")


@signed_in
async def patch_account(request):
    """A new password or a new e-mail address; both need the present password."""
    services, who = request.app[APP], request["who"]
    account_id = who["account_id"]
    body = await body_object(request)
    new_password, new_email = body.get("new_password"), body.get("email")
    if new_password is None and new_email is None:
        return error(400, "nothing to change")
    if new_password is not None and not security.valid_password(new_password):
        return error(400, "password: 12 to 128 characters")
    if new_email is not None and not (isinstance(new_email, str)
                                      and security.valid_email(security.normal_email(new_email))):
        return error(400, "that is not an e-mail address")
    former = await data.password_hash(services.db, account_id)     # read before it is verified
    refusal = await wrong_password(services, who, body.get("password"))
    if refusal:
        return refusal
    result = {}
    if new_email is not None:
        # Without mail the answer tells whether an address is in use: not to be asked address after address.
        if not services.email_change.allow(account_id, time.monotonic()):
            return error(429, "the address was changed a few times already, try again later")
        result["email"] = await services.accounts.change_email(services.db, services.mailer, account_id,
                                                              security.normal_email(new_email))
        if result["email"] == "taken":
            return error(409, "that address cannot be used")
    response = None
    if new_password is not None:
        hashed = await security.hash_password_async(new_password)
        # Every session and app token ends; the browser that made the change gets a new session. All of it with the
        # account's row held, and only where the password is still the one that was given.
        async with security.issuing(services.db, account_id, former, second_factor=False) as tx:
            if tx is None or not await security.credential_alive(tx, who["kind"], who["token_hash"]):
                return error(401, "sign in first")
            await data.set_password_hash(tx, account_id, hashed)
            await security.end_sessions_and_tokens(tx, account_id)
            if who["kind"] == "session":
                cookie, csrf = await security.create_session(tx, account_id)
        services.claims.end_for_account(account_id)
        await services.hub.close_for(account_id)
        services.known_address.forget(account_id)   # whoever signed in with the former password is not known now
        if who["kind"] == "session":
            response = web.json_response({"ok": True, **result, "csrf": csrf})
            set_cookie(response, cookie)
            # Keyed by the new password: this browser stays known when somebody is guessing.
            set_device(request, response, account_id, hashed, former)
    return response or ok(**result)


@signed_in
async def patch_preferences(request):
    """How the account's pages show things. No password: nothing here gives anything away or takes anything."""
    services = request.app[APP]
    unit = (await body_object(request)).get("unit")
    if unit not in ("F", "C"):
        return error(400, 'unit: "F" or "C"')
    await data.set_temp_unit(services.db, request["who"]["account_id"], unit)
    return ok()


@signed_in
async def delete_account(request):
    services, account_id = request.app[APP], request["who"]["account_id"]
    body = await body_object(request)
    account = await data.account(services.db, account_id)
    if account["is_admin"]:
        return error(409, "own_account")
    refusal = await wrong_password(services, request["who"], body.get("password"))
    if refusal:
        return refusal
    await services.devices.delete_account(account_id)
    response = ok()
    response.del_cookie(COOKIE, path="/", secure=True, httponly=True, samesite="Strict")
    return response


# ---------------------------------------------------------------- dongles

def status_word(row, online):
    """The pill of a dongle."""
    if row.blocked():
        return "blocked"
    if row.state == "needs_key":
        return "needs linking"
    return "online" if online else "offline"


@signed_in
async def get_dongles(request):
    services = request.app[APP]
    out = []
    for row in await data.dongles(services.db, request["who"]["account_id"]):
        online = services.store.online(row)
        state = services.store.state(row) or {}
        out.append({"ref": row.ref, "name": row.name, "online": online, "status": status_word(row, online),
                    "room": state.get("room"), "mode": state.get("mode")})
    return web.json_response({"dongles": out})


@signed_in
async def get_dongle(request):
    services = request.app[APP]
    row = await data.dongle(services.db, request["who"]["account_id"], request.match_info["ref"])
    if not row:
        return error(404, "not found")
    online = services.store.online(row)
    if online and services.store.caps(row) is None:
        services.spawn(services.store.opened(row))
    return web.json_response({
        "ref": row.ref, "name": row.name, "online": online, "status": status_word(row, online),
        "fw": row.firmware, "last_seen": row.last_seen, "blocked_until": row.blocked_until,
        "standing_block": row.standing_block, "state": services.store.state(row), "caps": services.store.caps(row)})


@signed_in
async def patch_dongle(request):
    services = request.app[APP]
    name = (await body_object(request)).get("name")
    if not isinstance(name, str) or not 0 < len(name.strip()) <= 64 or not name.strip().isprintable():
        return error(400, "a name of 1 to 64 characters")
    if not await data.rename_dongle(services.db, request["who"]["account_id"], request.match_info["ref"],
                                    name.strip()):
        return error(404, "not found")
    return ok()


@signed_in
async def delete_dongle(request):
    services, account_id = request.app[APP], request["who"]["account_id"]
    ref = request.match_info["ref"]
    if not await data.dongle(services.db, account_id, ref):
        return error(404, "not found")
    await services.devices.remove(account_id, ref)
    return ok()


@signed_in
async def post_unblock(request):
    services = request.app[APP]
    if not await services.devices.unblock(request["who"]["account_id"], request.match_info["ref"]):
        return error(404, "not found")
    return ok()


@signed_in
async def post_command(request):
    services = request.app[APP]
    fields = await body_object(request)
    status, body = await services.automations.command(request["who"]["account_id"], request.match_info["ref"], fields)
    return web.json_response(body, status=status)


# ---------------------------------------------------------------- tokens, health, socket

@signed_in
async def get_tokens(request):
    services = request.app[APP]
    return web.json_response({"tokens": await data.tokens(services.db, request["who"]["account_id"])})


@signed_in
async def delete_token(request):
    services, account_id = request.app[APP], request["who"]["account_id"]
    token_id = int(request.match_info["id"])
    row = await services.db.fetchone("SELECT token_hash FROM app_tokens WHERE account_id = %s AND id = %s",
                                     (account_id, token_id))
    if not row or not await data.delete_token(services.db, account_id, token_id):
        return error(404, "not found")
    await data.delete_push_of_credential(services.db, row["token_hash"])
    services.claims.end_for_credential(row["token_hash"])
    await services.hub.close_credential(row["token_hash"])
    return ok()


async def get_health(request):
    """For the installer and the administrator: the database answers, the broker is connected with both subscriptions
    and the start-up work has not failed; with it what the engine and the message queue do. To everybody else behind
    the web server, which sets X-MSB-Client on all it forwards, only that the web app answers."""
    services, who = request.app[APP], request["who"]
    if "X-MSB-Client" in request.headers:
        admin = bool(who) and who["kind"] == "session" and \
            (await data.account(services.db, who["account_id"]))["is_admin"]
        if not admin:
            return ok()
    await services.db.fetch("SELECT 1")
    if not (services.broker.connected and services.broker.connected.is_set()):
        return error(503, "broker not connected")
    if services.startup_failure:
        return error(503, "start-up work failed: " + services.startup_failure)
    # "ready" stays False until the start-up work has run through: the installer waits for it (steps.healthy).
    return ok(ready=services.ready, last_pass=services.automations.last_pass, queued=services.store.queued(),
              dropped=services.store.dropped)


async def get_ws(request):
    """The socket of pages and apps: {"type":"watch","dongle":"<ref>"} in; state, caps, online, removed out."""
    services, who = request.app[APP], request["who"]
    if not who:
        return error(401, "sign in first")
    if who["kind"] == "session" and not same_origin(request):
        return error(403, "request from another site")
    socket = web.WebSocketResponse(heartbeat=30, max_msg_size=1024)
    await socket.prepare(request)
    transport = request.transport
    await services.hub.attach(socket, who["account_id"], who["token_hash"], who["kind"],
                              abort=lambda: transport and transport.abort())
    try:
        async for message in socket:
            if message.type != WSMsgType.TEXT:
                continue
            try:
                value = json.loads(message.data)
            except (ValueError, RecursionError):
                continue
            if isinstance(value, dict) and value.get("type") == "watch":
                # The upgrade counted once; every watch costs work and is counted too.
                if not services.watch_limit.allow(who["token_hash"], time.monotonic()):
                    await socket.close(code=1013, message=b"too many requests")
                    break
                ref = value.get("dongle")
                try:
                    known = isinstance(ref, str) and _REF.fullmatch(ref)
                    if not known or not await services.hub.watch(socket, ref):
                        services.hub.reply(socket, {"type": "removed",
                                                    "dongle": ref if known else None, "data": None})
                except (BrokerError, *Unavailable) as failure:
                    log.warning("watch failed: %s", failure.__class__.__name__)
    finally:
        services.hub.detach(socket)
    return socket


# ---------------------------------------------------------------- outside /api/

async def post_enrol(request):
    services = request.app[APP]
    status, answer = services.enrol.handle(await request.read())
    if answer is None:
        return reply(services, status)
    return web.Response(body=json.dumps(answer, separators=(",", ":")).encode("ascii"),
                        content_type="application/json")


def _remember_check(path, value):
    """Keeps the last 20 values that arrived, one a line, where the installer (root) reads them."""
    try:
        seen = path.read_text(encoding="ascii").splitlines()
    except FileNotFoundError:
        seen = []
    path.write_text("".join(f"{line}\n" for line in [*seen, value][-20:]), encoding="ascii")


async def get_setup_check(request):
    services = request.app[APP]
    value = request.match_info["random"]
    if not _CHECK.fullmatch(value):
        return reply(services, 404)
    await asyncio.to_thread(_remember_check, pathlib.Path(services.settings.setup_check), value)
    # On to the sign-in page: opening the installer's check address is also the first sign-in.
    return web.Response(status=302, headers={"Location": "/"})


def page_handler(root, name):
    async def handler(request):
        content = await asyncio.to_thread((root / name).read_bytes)
        kind = TYPES[pathlib.Path(name).suffix]
        return web.Response(body=content, content_type=kind, charset=None if kind == "image/png" else "utf-8")
    return handler


def add_routes(app, web_root):
    r = app.router
    r.add_get("/api/v1/session", get_session, allow_head=False)
    r.add_post("/api/v1/session", post_session)
    r.add_delete("/api/v1/session", delete_session)
    r.add_post("/api/v1/account/confirm", post_account_confirm)
    r.add_post("/api/v1/claims", post_claims)
    r.add_get("/api/v1/claims/{ref}", get_claim, allow_head=False)
    r.add_delete("/api/v1/claims/{ref}", delete_claim)
    r.add_post("/api/v1/claims/{ref}/session", post_claim_session)
    r.add_post("/api/v1/reset", post_reset)
    r.add_post("/api/v1/reset/{token}", post_reset_token)
    r.add_post("/api/v1/confirm/{token}", post_confirm_token)
    r.add_get("/api/v1/account", get_account, allow_head=False)
    r.add_patch("/api/v1/account", patch_account)
    r.add_delete("/api/v1/account", delete_account)
    r.add_patch("/api/v1/preferences", patch_preferences)
    r.add_get("/api/v1/dongles", get_dongles, allow_head=False)
    r.add_get("/api/v1/dongles/{ref}", get_dongle, allow_head=False)
    r.add_patch("/api/v1/dongles/{ref}", patch_dongle)
    r.add_delete("/api/v1/dongles/{ref}", delete_dongle)
    r.add_post("/api/v1/dongles/{ref}/unblock", post_unblock)
    r.add_post("/api/v1/dongles/{ref}/command", post_command)
    r.add_get("/api/v1/tokens", get_tokens, allow_head=False)
    r.add_delete(r"/api/v1/tokens/{id:\d{1,18}}", delete_token)
    r.add_get("/api/v1/health", get_health, allow_head=False)
    r.add_get("/api/v1/ws", get_ws, allow_head=False)
    r.add_post("/dongle/v1/enrol", post_enrol)
    r.add_get("/setup-check/{random}", get_setup_check, allow_head=False)
    root = pathlib.Path(web_root)
    r.add_get("/", page_handler(root, "index.html"))
    for name in (*PAGES, *ASSETS):
        r.add_get("/" + name, page_handler(root, name))
