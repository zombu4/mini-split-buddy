# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The administrator's routes (design 9.6). To anyone but a signed-in administrator's browser they do not exist."""
import logging
import time

from aiohttp import web

from msbweb import admin_data, data, totp
from msbweb.api import (ADMIN_PREFIX, APP, CHANGING, address, body_object, check_change, error, ok, reply,
                        try_second_factor, wrong_password, TOO_MANY_CODES)

log = logging.getLogger("msbweb.admin")

PENDING_LIFE = 600   # how long a new secret waits for its first code


def admin_only(handler):
    """A cookie session whose account row, read now, is an administrator that is not disabled. Then, for a change,
    the Origin and CSRF rules."""
    async def wrapped(request):
        services, who = request.app[APP], request["who"]
        account = None
        if who and who["kind"] == "session":
            account = await data.account(services.db, who["account_id"])
        if not account or not account["is_admin"] or account["disabled"]:
            return reply(services, 404)
        if request.method in CHANGING:
            refusal = check_change(request)
            if refusal:
                return refusal
        request["admin"] = {"id": account["id"], "user": account["username"]}
        return await handler(request)
    return wrapped


def whole_number(text, default):
    if text is None:
        return default
    if not (text.isascii() and text.isdigit() and len(text) <= 18):
        raise web.HTTPBadRequest(text='{"error": "not a number"}', content_type="application/json")
    return int(text)


@admin_only
async def get_accounts(request):
    services = request.app[APP]
    rows = await admin_data.accounts_after(services.db, whole_number(request.query.get("after"), 0))
    return web.json_response({"accounts": rows, "next": rows[-1]["id"] if len(rows) == 50 else None})


async def target_account(request):
    """The account a route names, or None."""
    return await admin_data.account_row(request.app[APP].db, int(request.match_info["id"]))


async def record(request, action, target, dongles):
    """The audit row, before the step, and a line in the journal."""
    services = request.app[APP]
    await admin_data.add_audit(services.db, request["admin"], action, {"id": target["id"], "user": target["user"]},
                               dongles, address(request))
    log.warning("administrator %s: %s account %s (%d dongles)", request["admin"]["user"], action, target["user"],
                dongles)


async def change_account(request, action, step, own_refused):
    services = request.app[APP]
    target = await target_account(request)
    if not target:
        return error(404, "not found")
    if own_refused and target["id"] == request["admin"]["id"]:
        return error(409, "own_account")
    await record(request, action, target, target["dongles"])
    await step(target["id"])
    return web.json_response(await admin_data.account_row(services.db, target["id"]))


@admin_only
async def post_disable(request):
    return await change_account(request, "disable", request.app[APP].devices.disable_account, True)


@admin_only
async def post_enable(request):
    return await change_account(request, "enable", request.app[APP].devices.enable_account, False)


@admin_only
async def delete_account(request):
    services = request.app[APP]
    body = await body_object(request)
    target = await target_account(request)
    if not target:
        return error(404, "not found")
    if target["id"] == request["admin"]["id"]:
        return error(409, "own_account")
    refusal = await wrong_password(services, request["who"], body.get("password"))
    if refusal:
        return refusal
    await record(request, "delete", target, target["dongles"])
    await services.devices.delete_account(target["id"])
    return ok()


@admin_only
async def get_blocked(request):
    return web.json_response(await admin_data.blocked(request.app[APP].db))


@admin_only
async def post_unblock(request):
    services, ref = request.app[APP], request.match_info["ref"]
    found = [b for b in await admin_data.blocked(services.db) if b["ref"] == ref]
    if not found:
        return error(404, "not found")
    target = await admin_data.account_row(services.db, found[0]["account"])
    await record(request, "unblock", target, target["dongles"])
    await services.devices.unblock(None, ref)
    return ok()


@admin_only
async def get_audit(request):
    before = whole_number(request.query.get("before"), None)
    return web.json_response(await admin_data.audit_before(request.app[APP].db, before))


@admin_only
async def put_signup(request):
    """The sign-up switch."""
    services = request.app[APP]
    on = (await body_object(request)).get("open")
    if not isinstance(on, bool):
        return error(400, "open: true or false")
    await record(request, "signup_on" if on else "signup_off", {"id": 0, "user": ""}, 0)
    await data.set_signup(services.db, on)
    return ok(open=on)


@admin_only
async def post_totp_start(request):
    """A new secret for an authenticator. It counts only once a code of it is confirmed."""
    services, account_id = request.app[APP], request["admin"]["id"]
    body = await body_object(request)
    refusal = await wrong_password(services, request["who"], body.get("password"))
    if refusal:
        return refusal
    # One that is on is turned off first, which takes a code: session and password alone cannot replace it.
    if (await data.totp(services.db, account_id))[0] is not None:
        return error(409, "the second factor is on already")
    secret = totp.new_secret()
    services.totp_pending[account_id] = (secret, time.monotonic() + PENDING_LIFE)
    return web.json_response({"secret": totp.text_of(secret), "link": totp.link(secret, request["admin"]["user"])})


@admin_only
async def post_totp_confirm(request):
    """The first code of the new secret turns it on; the recovery codes are shown this once."""
    services, who, account_id = request.app[APP], request["who"], request["admin"]["id"]
    code = (await body_object(request)).get("code")
    if (await data.totp(services.db, account_id))[0] is not None:
        return error(409, "the second factor is on already")
    now = time.monotonic()
    secret, expiry = services.totp_pending.get(account_id, (None, 0))
    if secret is None or now >= expiry:
        return error(409, "start again")
    # Full, compare and add with no await between.
    if services.second_factor.full(account_id, now):
        return error(429, "too many wrong codes, try again in a few minutes")
    step = totp.match(secret, code, time.time()) if isinstance(code, str) else None
    if step is None:
        services.second_factor.add(account_id, now)
        return error(403, "wrong code")
    del services.totp_pending[account_id]
    codes = totp.new_recovery_codes()
    async with services.db.transaction() as tx:
        await tx.execute("UPDATE accounts SET totp_secret = %s, totp_last_step = %s WHERE id = %s",
                         (secret, step, account_id))
        await tx.execute("DELETE FROM recovery_codes WHERE account_id = %s", (account_id,))
        for one in codes:
            await tx.execute("INSERT INTO recovery_codes (account_id, code_hash) VALUES (%s, %s)",
                             (account_id, totp.recovery_hash(one)))
        # What was signed in without a code ends, all but the session that turned it on.
        await tx.execute("DELETE FROM sessions WHERE account_id = %s AND token_hash <> %s",
                         (account_id, who["token_hash"]))
        await tx.execute("DELETE FROM app_tokens WHERE account_id = %s", (account_id,))
        await tx.execute("DELETE FROM push_subscriptions WHERE account_id = %s AND credential_hash <> %s",
                         (account_id, who["token_hash"]))
    # A link line made before would still add a dongle to the account.
    services.claims.end_for_account(account_id)
    await services.hub.close_for(account_id)
    return ok(recovery=codes)


@admin_only
async def post_totp_off(request):
    services, account_id = request.app[APP], request["admin"]["id"]
    body = await body_object(request)
    refusal = await wrong_password(services, request["who"], body.get("password"))
    if refusal:
        return refusal
    secret, last_step = await data.totp(services.db, account_id)
    if secret is None:
        return error(409, "the second factor is off")
    code = body.get("code")
    if not (isinstance(code, str) and len(code) <= 32):
        return error(403, "wrong code")
    outcome = await try_second_factor(services, account_id, secret, last_step, code)
    if outcome == "limited":
        return error(429, TOO_MANY_CODES)
    if outcome == "wrong":
        return error(403, "wrong code")
    async with services.db.transaction() as tx:
        await tx.execute("UPDATE accounts SET totp_secret = NULL, totp_last_step = NULL WHERE id = %s",
                         (account_id,))
        await tx.execute("DELETE FROM recovery_codes WHERE account_id = %s", (account_id,))
    return ok()


def add_routes(app):
    r = app.router
    r.add_get(ADMIN_PREFIX + "accounts", get_accounts, allow_head=False)
    r.add_post(ADMIN_PREFIX + r"accounts/{id:\d{1,18}}/disable", post_disable)
    r.add_post(ADMIN_PREFIX + r"accounts/{id:\d{1,18}}/enable", post_enable)
    r.add_delete(ADMIN_PREFIX + r"accounts/{id:\d{1,18}}", delete_account)
    r.add_get(ADMIN_PREFIX + "blocked", get_blocked, allow_head=False)
    r.add_post(ADMIN_PREFIX + "blocked/{ref}/unblock", post_unblock)
    r.add_get(ADMIN_PREFIX + "audit", get_audit, allow_head=False)
    r.add_put(ADMIN_PREFIX + "signup", put_signup)
    r.add_post(ADMIN_PREFIX + "totp/start", post_totp_start)
    r.add_post(ADMIN_PREFIX + "totp/confirm", post_totp_confirm)
    r.add_post(ADMIN_PREFIX + "totp/off", post_totp_off)
