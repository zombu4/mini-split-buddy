# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Automations, time and place, website notices and Web Push under /api/v1/ (the automations design, section 9).

Every route asks for a sign-in and passes api.guard (same origin and CSRF token for a browser, JSON, request limit).
A dongle or a rule of another account answers like none.
"""
import hashlib
import json
import time

from aiohttp import web

from msbweb import autorules, data, limits, locks, timing, webpush
from msbweb.api import APP, body_object, error, ok, signed_in

NO_ZONE = "set your time zone first"
NO_PLACE = "set your place first"
NO_MAIL = "mail is not set up on this server"


async def _dongle(request):
    """(services, account id, the dongle's row or None)."""
    services, account_id = request.app[APP], request["who"]["account_id"]
    return services, account_id, await data.dongle(services.db, account_id, request.match_info["ref"])


def _view(rule):
    keys = ("id", "name", "enabled", "trigger", "only_if", "actions", "notify", "next_due", "last_fired",
            "last_result")
    return {k: rule[k] for k in keys}


async def _needs(engine, account_id, ref, rule):
    """Why a rule cannot be switched on for want of a time zone or place, or None."""
    trigger, only_if = rule["trigger"], rule["only_if"]
    clocked = trigger["type"] in ("time", "sun") or only_if["from"] is not None \
        or len(trigger.get("days", range(7))) < 7
    if not clocked:
        return None
    tz, _, place = await engine.zone(account_id, ref)
    if tz is None:
        return NO_ZONE
    if trigger["type"] == "sun" and place is None:
        return NO_PLACE
    return None


async def _fit_problem(services, account_id, row, actions):
    """Why the dongle cannot be given these actions, or None."""
    if not actions:
        return None
    try:
        autorules.check_fits(actions, await services.automations.capabilities(account_id, row))
    except autorules.Bad as bad:
        return str(bad)
    return None


async def _room_warnings(db, account_id, ref):
    return [f"\"{a}\" and \"{b}\" overlap: the unit may go back and forth between them."
            for a, b in autorules.overlapping_rooms(await data.automations(db, account_id, ref))]


async def _full(db, account_id, ref, adding=1):
    total, each = await data.count_automations(db, account_id)
    if each.get(ref, 0) + adding > limits.number("automations_per_dongle"):
        return "this dongle has 20 automations; remove one first"
    if total + adding > limits.number("automations_per_account"):
        return "this account has 100 automations; remove one first"
    return None


# ---------------------------------------------------------------- rules

@signed_in
async def get_rules(request):
    services, account_id, row = await _dongle(request)
    if not row:
        return error(404, "not found")
    engine = services.automations
    rules = await data.automations(services.db, account_id, row.ref)
    names = {r["id"]: r["name"] for r in rules}
    waiting = [{"field": p["field"], "value": json.loads(p["value"]), "due": p["due"],
                "rule": names.get(p["automation_id"], ""), "restore": p["step"] == "restore",
                "sent": bool(p["sends"] or (p["field"] == "self_clean" and p["step"]))}
               for p in await data.pending(services.db, account_id, row.ref)]
    tz, name, place = await engine.zone(account_id, row.ref)
    return web.json_response({
        "name": row.name, "automations": [_view(r) for r in rules], "pending": waiting,
        "offers": autorules.offers(await engine.capabilities(account_id, row)),
        "timezone": name, "place": place is not None,
        "warnings": await _room_warnings(services.db, account_id, row.ref)})


async def _store_rules(services, account_id, ref, rules):
    """Inserts rules with their next times, all counted from one moment, in one transaction: a stop of the server
    leaves no rule whose first time would be counted from a later start. Returns their numbers."""
    now = services.automations.clock()
    columns = [await services.automations.new_columns(account_id, rule, now) for rule in rules]
    numbers = []
    async with services.db.transaction() as tx:
        for rule, next_columns in zip(rules, columns):
            numbers.append(await data.add_automation(tx, account_id, ref, rule))
            await data.update_automation(tx, account_id, numbers[-1], **next_columns)
    return numbers


async def _add_rules(services, account_id, row, rules):
    """Adds checked rules to a dongle, all of them or none: ([their numbers], None) or (None, the error reply)."""
    for rule in rules:
        rule["ref"] = row.ref
    # Counted and added under the account's lock: requests side by side cannot pass the limits.
    async with locks.account(account_id):
        full = await _full(services.db, account_id, row.ref, len(rules))
        if full:
            return None, error(409, full)
        for rule in rules:
            problem = await _fit_problem(services, account_id, row, rule["actions"])
            if not problem and rule["enabled"]:
                problem = await _needs(services.automations, account_id, row.ref, rule)
            if problem:
                return None, error(409, problem)
        numbers = await _store_rules(services, account_id, row.ref, rules)
    await services.automations.refresh()
    return numbers, None


@signed_in
async def post_rule(request):
    services, account_id, row = await _dongle(request)
    body = await body_object(request)
    if not row:
        return error(404, "not found")
    try:
        rule = autorules.check_rule(body)
    except autorules.Bad as bad:
        return error(400, str(bad))
    numbers, refused = await _add_rules(services, account_id, row, [rule])
    return refused or ok(id=numbers[0], warnings=await _room_warnings(services.db, account_id, row.ref))


@signed_in
async def post_pair(request):
    """Two rules saved together (the "on and off times"): both or neither."""
    services, account_id, row = await _dongle(request)
    body = await body_object(request)
    if not row:
        return error(404, "not found")
    rules = body.get("rules")
    if set(body) != {"rules"} or not isinstance(rules, list) or len(rules) != 2:
        return error(400, "rules: two of them")
    try:
        rules = [autorules.check_rule(rule) for rule in rules]
    except autorules.Bad as bad:
        return error(400, str(bad))
    numbers, refused = await _add_rules(services, account_id, row, rules)
    return refused or ok(ids=numbers, warnings=await _room_warnings(services.db, account_id, row.ref))


@signed_in
async def patch_rule(request):
    services, account_id, row = await _dongle(request)
    body = await body_object(request)
    rule_id = int(request.match_info["id"])
    if not row or not await data.automation(services.db, account_id, row.ref, rule_id):
        return error(404, "not found")
    parts = ("name", "enabled", "trigger", "only_if", "actions", "notify")
    if not body or not set(body) <= set(parts):
        return error(400, "nothing to change, or an unknown key")
    # Read, merged, checked and stored under the dongle's lock: edits side by side do not undo each other.
    async with services.automations.locked(row.ref):
        old = await data.automation(services.db, account_id, row.ref, rule_id)
        if not old:
            return error(404, "not found")
        merged = {**{k: old[k] for k in parts}, **body}
        if set(body) == {"enabled"} and body["enabled"] is False:
            new = merged                # a rule can be switched off whatever is wrong with it
        else:
            try:
                new = autorules.check_rule(merged)
            except autorules.Bad as bad:
                return error(400, str(bad))
        switched_on = new["enabled"] and not old["enabled"]
        changed = {k for k in ("trigger", "only_if", "actions") if new[k] != old[k]}
        if new["enabled"] and (switched_on or changed):
            problem = (await _fit_problem(services, account_id, row, new["actions"])
                       or await _needs(services.automations, account_id, row.ref, new))
            if problem:
                return error(409, problem)
        columns = {"name": new["name"], "enabled": new["enabled"], "body": data.rule_body(new)}
        if switched_on or "trigger" in changed:
            columns["armed"] = None
        if "trigger" in changed:
            columns["last_date"] = None
        after = {**old, **new, "last_date": columns.get("last_date", old["last_date"])}
        await services.automations.change_rule(account_id, after, columns,
                                               drop=bool(changed) or not new["enabled"],
                                               reschedule=bool(changed) or switched_on or not new["enabled"])
    await services.automations.refresh()
    return ok(warnings=await _room_warnings(services.db, account_id, row.ref))


@signed_in
async def delete_rule(request):
    services, account_id, row = await _dongle(request)
    rule_id = int(request.match_info["id"])
    if not row or not await data.automation(services.db, account_id, row.ref, rule_id):
        return error(404, "not found")
    async with services.automations.locked(row.ref):
        if not await services.automations.delete_rule(account_id, row.ref, rule_id):
            return error(404, "not found")
    await services.automations.refresh()
    return ok()


@signed_in
async def post_run(request):
    services, account_id, row = await _dongle(request)
    if not row:
        return error(404, "not found")
    # The rule as it is once the edits before this request are stored.
    async with services.automations.locked(row.ref):
        rule = await data.automation(services.db, account_id, row.ref, int(request.match_info["id"]))
        if not rule:
            return error(404, "not found")
        if not rule["actions"]:
            return error(409, "this rule only sends a notice")
        try:
            autorules.check_actions(rule["actions"])        # a rule stored by an earlier release
        except autorules.Bad as bad:
            return error(409, str(bad))
        if not services.commands.bucket.allow(account_id, time.monotonic()):
            return error(429, "too many commands, wait a moment")
        problem = await _fit_problem(services, account_id, row, rule["actions"])
        if problem:
            return error(409, problem)
        return ok(result=await services.automations.run_now(account_id, rule))


@signed_in
async def delete_waiting(request):
    services, account_id, row = await _dongle(request)
    field = request.match_info["field"]
    # Any waiting field: what a clean puts back is named as the dongle's extras are.
    if not row or not await services.automations.cancel(account_id, row.ref, field):
        return error(404, "not found")
    return ok()


@signed_in
async def put_order(request):
    services, account_id, row = await _dongle(request)
    ids = (await body_object(request)).get("ids")
    if not row:
        return error(404, "not found")
    # Under both locks of a rule change, and in one transaction: no firing and no failure sees half an order.
    async with locks.account(account_id):
        async with services.automations.locked(row.ref):
            async with services.db.transaction() as tx:
                held = [r["id"] for r in await data.automations(tx, account_id, row.ref)]
                if not isinstance(ids, list) or not all(type(i) is int for i in ids) or sorted(ids) != sorted(held):
                    return error(400, "ids: every rule of this dongle, once")
                for position, rule_id in enumerate(ids, 1):
                    await data.set_rule_position(tx, account_id, row.ref, rule_id, position)
    return ok()


@signed_in
async def post_copy(request):
    """Copies the rules of another dongle of the account, each checked against this one."""
    services, account_id, row = await _dongle(request)
    source_ref = (await body_object(request)).get("from")
    source = row and isinstance(source_ref, str) and await data.dongle(services.db, account_id, source_ref)
    if not source or source.ref == row.ref:
        return error(404, "not found")
    copied, skipped = 0, []
    for rule in await data.automations(services.db, account_id, source.ref):
        try:
            autorules.check_actions(rule["actions"])
        except autorules.Bad as bad:
            skipped.append({"name": rule["name"], "why": str(bad)})
            continue
        async with locks.account(account_id):           # as in _add_rules
            why = (await _full(services.db, account_id, row.ref)
                   or await _fit_problem(services, account_id, row, rule["actions"]))
            if why:
                skipped.append({"name": rule["name"], "why": why})
                continue
            new = dict(rule, ref=row.ref)
            if new["enabled"] and await _needs(services.automations, account_id, row.ref, new):
                new["enabled"] = False
            await _store_rules(services, account_id, row.ref, [new])
        copied += 1
    await services.automations.refresh()
    return ok(copied=copied, skipped=skipped)


# ---------------------------------------------------------------- time, place, filter and notice switches

def _zone_and_place(body, out):
    """Puts timezone, latitude and longitude of the request into out; returns why not, or None."""
    if "timezone" in body:
        name = body["timezone"]
        if name is not None and timing.zone(name) is None:
            return "that is not a time zone"
        out["timezone"] = name
    if "latitude" in body or "longitude" in body:
        latitude, longitude = body.get("latitude"), body.get("longitude")
        if latitude is None and longitude is None:
            out["latitude"] = out["longitude"] = None
        else:
            if not (type(latitude) in (int, float) and -90 <= latitude <= 90
                    and type(longitude) in (int, float) and -180 <= longitude <= 180):
                return "latitude -90 to 90 and longitude -180 to 180, both or neither"
            out["latitude"], out["longitude"] = round(float(latitude), 3), round(float(longitude), 3)
    return None


async def _dongle_document(services, account_id, ref):
    held = await data.dongle_settings(services.db, account_id, ref)
    tz, name, place = await services.automations.zone(account_id, ref)
    return {"timezone": held["timezone"], "latitude": held["latitude"], "longitude": held["longitude"],
            "effective_timezone": name, "has_place": place is not None, "filter_hours": held["filter_hours"],
            "run_hours": held["run_seconds"] // 3600, "filter_due": held["filter_told"]}


@signed_in
async def get_dongle_settings(request):
    services, account_id, row = await _dongle(request)
    if not row:
        return error(404, "not found")
    return web.json_response(await _dongle_document(services, account_id, row.ref))


@signed_in
async def patch_dongle_settings(request):
    services, account_id, row = await _dongle(request)
    body = await body_object(request)
    if not row:
        return error(404, "not found")
    if not body or not set(body) <= {"timezone", "latitude", "longitude", "filter_hours"}:
        return error(400, "nothing to change, or an unknown key")
    columns = {}
    problem = _zone_and_place(body, columns)
    if problem:
        return error(400, problem)
    if "filter_hours" in body:
        hours = body["filter_hours"]
        if hours is not None and not (type(hours) is int and 20 <= hours <= 5000):
            return error(400, "filter hours: 20 to 5000, or none")
        columns["filter_hours"], columns["filter_told"], columns["filter_event"] = hours, False, None

    async def change(db):
        await data.set_dongle_settings(db, account_id, row.ref, **columns)

    await services.automations.zone_changes(account_id, row.ref, change)
    return ok()


@signed_in
async def post_filter_reset(request):
    services, account_id, row = await _dongle(request)
    if not row:
        return error(404, "not found")
    await services.automations.reset_filter(account_id, row.ref)
    return ok()


async def _account_document(services, account_id):
    held = await data.time_settings(services.db, account_id)
    return {"timezone": held["timezone"], "latitude": held["latitude"], "longitude": held["longitude"],
            "notify_web": held["notify_web"], "notify_push": held["notify_push"],
            "notify_mail": held["notify_mail"], "mail_available": services.mailer.available,
            "mail_confirmed": held["email_confirmed"]}


@signed_in
async def get_account_settings(request):
    services = request.app[APP]
    return web.json_response(await _account_document(services, request["who"]["account_id"]))


@signed_in
async def patch_account_settings(request):
    services, account_id = request.app[APP], request["who"]["account_id"]
    body = await body_object(request)
    switches = ("notify_web", "notify_push", "notify_mail")
    if not body or not set(body) <= {"timezone", "latitude", "longitude", *switches}:
        return error(400, "nothing to change, or an unknown key")
    columns = {}
    problem = _zone_and_place(body, columns)
    if problem:
        return error(400, problem)
    for key in switches:
        if key in body:
            if type(body[key]) is not bool:
                return error(400, f"{key}: true or false")
            columns[key] = body[key]
    if columns.get("notify_mail") and not services.mailer.available:
        return error(409, NO_MAIL)

    async def change(db):
        await data.set_time_settings(db, account_id, **columns)

    await services.automations.zone_changes(account_id, None, change)
    return ok()


# ---------------------------------------------------------------- website notices

@signed_in
async def get_notices(request):
    services, account_id = request.app[APP], request["who"]["account_id"]
    rows = await data.notices(services.db, account_id, int(time.time()))
    return web.json_response({"notices": rows, "unread": sum(1 for r in rows if not r["seen"])})


@signed_in
async def post_notices_seen(request):
    services, account_id = request.app[APP], request["who"]["account_id"]
    up_to = (await body_object(request)).get("up_to")
    if type(up_to) is not int or up_to < 0:
        return error(400, "up_to: the newest notice that was seen")
    await data.see_notices(services.db, account_id, up_to)
    return ok()


# ---------------------------------------------------------------- Web Push

@signed_in
async def get_push_key(request):
    services = request.app[APP]
    return web.json_response({"key": webpush.public_key(await services.webpush.key())})


@signed_in
async def get_subscriptions(request):
    services, who = request.app[APP], request["who"]
    rows = await data.push_subscriptions(services.db, who["account_id"])
    out = []
    for row in rows:
        url = webpush.check_endpoint(row["endpoint"])
        # The address itself lets its holder be pushed to: only its service is named.
        out.append({"id": row["id"], "service": url.raw_host if url else "unknown", "created": row["created"],
                    "this": row["credential_hash"] == who["token_hash"]})
    return web.json_response({"subscriptions": out})


@signed_in
async def post_subscription(request):
    services, who = request.app[APP], request["who"]
    account_id = who["account_id"]
    body = await body_object(request)
    endpoint, p256dh, auth = body.get("endpoint"), body.get("p256dh"), body.get("auth")
    if webpush.check_endpoint(endpoint) is None:
        return error(400, "that is not the address of a known push service")
    if not (isinstance(p256dh, str) and len(p256dh) <= 100 and isinstance(auth, str) and len(auth) <= 40
            and webpush.check_keys(p256dh, auth)):
        return error(400, "bad subscription keys")
    digest = hashlib.sha256(endpoint.encode("ascii")).digest()
    # An address another account holds moves only to who has the browser's own keys of it.
    number, why = await data.save_push(services.db, account_id, who["token_hash"], digest, endpoint, p256dh, auth,
                                       int(time.time()), enroll=body.get("enroll") is True)
    if why == "removed":
        return error(410, "this device is not on the list for push notices: allow it on the device again")
    if why:
        return error(409, "that address cannot be used" if why == "taken"
                     else "this account has 8 devices with push; remove one first")
    return ok(id=number)


@signed_in
async def delete_subscription(request):
    services, account_id = request.app[APP], request["who"]["account_id"]
    subscription = (await body_object(request)).get("id")
    if type(subscription) is not int or not await data.delete_push(services.db, account_id, subscription):
        return error(404, "not found")
    return ok()


@signed_in
async def post_push_test(request):
    services, account_id = request.app[APP], request["who"]["account_id"]
    if not services.push_test.allow(account_id, time.monotonic()):
        return error(429, "a test was sent a few times already, try again later")
    return ok(sent=await services.notifier.test(account_id))


def add_routes(app):
    r = app.router
    base = "/api/v1/dongles/{ref}/automations"
    one = base + r"/{id:\d{1,18}}"
    r.add_get(base, get_rules, allow_head=False)
    r.add_post(base, post_rule)
    r.add_post(base + "/pair", post_pair)
    r.add_put(base + "/order", put_order)
    r.add_post(base + "/copy", post_copy)
    r.add_patch(one, patch_rule)
    r.add_delete(one, delete_rule)
    r.add_post(one + "/run", post_run)
    r.add_delete("/api/v1/dongles/{ref}/automation-pending/{field}", delete_waiting)
    r.add_get("/api/v1/dongles/{ref}/automation-settings", get_dongle_settings, allow_head=False)
    r.add_patch("/api/v1/dongles/{ref}/automation-settings", patch_dongle_settings)
    r.add_post("/api/v1/dongles/{ref}/filter-reset", post_filter_reset)
    r.add_get("/api/v1/automation-settings", get_account_settings, allow_head=False)
    r.add_patch("/api/v1/automation-settings", patch_account_settings)
    r.add_get("/api/v1/notices", get_notices, allow_head=False)
    r.add_post("/api/v1/notices/seen", post_notices_seen)
    r.add_get("/api/v1/push/key", get_push_key, allow_head=False)
    r.add_get("/api/v1/push/subscriptions", get_subscriptions, allow_head=False)
    r.add_post("/api/v1/push/subscriptions", post_subscription)
    r.add_delete("/api/v1/push/subscriptions", delete_subscription)
    r.add_post("/api/v1/push/test", post_push_test)
