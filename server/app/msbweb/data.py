# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The one module through which a person's own data is read and changed.

Every function takes the account's id right after the database and puts it into the query, so a dongle or a token of
another account behaves exactly as one that does not exist.
"""
import hmac
import json
import time
from dataclasses import dataclass

from msbweb import limits
from msbweb.db import Duplicate, Unavailable


@dataclass
class Device:
    login: str           # 32 hex: the MQTT user name. Never sent to a page.
    ref: str             # the name pages and apps use
    account_id: int
    state: str           # adding, linked, removing, needs_key
    name: str
    firmware: str
    protocol: int
    last_seen: int | None
    blocked_until: int | None
    standing_block: bool
    last_block: int | None
    prev_block: int | None

    def blocked(self, now=None):
        now = time.time() if now is None else now
        return bool(self.standing_block) or (self.blocked_until is not None and self.blocked_until > now)


# The columns of a Device, in the names of its fields.
DEVICE_COLUMNS = ("LOWER(HEX(id)) AS login, ref, account_id, state, name, firmware, protocol, last_seen, "
                  "blocked_until, standing_block, last_block, prev_block")


def device_from(row):
    if row is None:
        return None
    row["standing_block"] = bool(row["standing_block"])
    return Device(**row)


async def dongles(db, account_id):
    """The dongles a person sees: not the ones being added or removed this moment."""
    rows = await db.fetch(f"SELECT {DEVICE_COLUMNS} FROM devices WHERE account_id = %s "
                          "AND state IN ('linked','needs_key') ORDER BY created, ref", (account_id,))
    return [device_from(r) for r in rows]


async def dongles_all(db, account_id):
    """Every row of the account, whatever its state: for disabling and deleting."""
    rows = await db.fetch(f"SELECT {DEVICE_COLUMNS} FROM devices WHERE account_id = %s", (account_id,))
    return [device_from(r) for r in rows]


async def dongle_any_state(db, account_id, ref):
    """The row of this account with this reference, whatever its state: for the steps that change it."""
    row = await db.fetchone(f"SELECT {DEVICE_COLUMNS} FROM devices WHERE account_id = %s AND ref = %s",
                            (account_id, ref))
    return device_from(row)


async def dongle(db, account_id, ref):
    """One dongle of this account as a person sees it, or None."""
    device = await dongle_any_state(db, account_id, ref)
    return device if device and device.state in ("linked", "needs_key") else None


async def rename_dongle(db, account_id, ref, name):
    return await db.execute("UPDATE devices SET name = %s WHERE account_id = %s AND ref = %s "
                            "AND state IN ('linked','needs_key')", (name, account_id, ref))


async def set_dongle_state(db, account_id, ref, state):
    return await db.execute("UPDATE devices SET state = %s WHERE account_id = %s AND ref = %s",
                            (state, account_id, ref))


async def set_block(db, account_id, ref, blocked_until, standing, last_block, prev_block):
    return await db.execute(
        "UPDATE devices SET blocked_until = %s, standing_block = %s, last_block = %s, prev_block = %s "
        "WHERE account_id = %s AND ref = %s", (blocked_until, standing, last_block, prev_block, account_id, ref))


async def set_hello(db, account_id, ref, firmware, protocol, name):
    """What a dongle says about itself. Its name is taken only while the row has none (the person's name stays)."""
    return await db.execute(
        "UPDATE devices SET firmware = %s, protocol = %s, name = IF(name = '', %s, name) "
        "WHERE account_id = %s AND ref = %s", (firmware, protocol, name, account_id, ref))


async def set_last_seen(db, account_id, ref, when):
    return await db.execute("UPDATE devices SET last_seen = %s WHERE account_id = %s AND ref = %s",
                            (when, account_id, ref))


async def delete_dongle_row(db, account_id, ref):
    return await db.execute("DELETE FROM devices WHERE account_id = %s AND ref = %s", (account_id, ref))


async def account(db, account_id):
    """The account's own row without the password hash, or None."""
    row = await db.fetchone("SELECT id, username, email, email_confirmed, is_admin, disabled, deleting, created, "
                            "last_signin, temp_unit FROM accounts WHERE id = %s", (account_id,))
    if row:
        for key in ("email_confirmed", "is_admin", "disabled", "deleting"):
            row[key] = bool(row[key])
    return row


async def password_hash(db, account_id):
    row = await db.fetchone("SELECT password_hash FROM accounts WHERE id = %s", (account_id,))
    return row["password_hash"] if row else None


async def set_password_hash(db, account_id, value):
    return await db.execute("UPDATE accounts SET password_hash = %s WHERE id = %s", (value, account_id))


async def set_temp_unit(db, account_id, unit):
    return await db.execute("UPDATE accounts SET temp_unit = %s WHERE id = %s", (unit, account_id))


async def set_email(db, account_id, email, confirmed):
    return await db.execute("UPDATE accounts SET email = %s, email_confirmed = %s WHERE id = %s",
                            (email, confirmed, account_id))


async def totp(db, account_id):
    """(secret, last used time step) of the account's second factor; the secret is None while it is off."""
    row = await db.fetchone("SELECT totp_secret, totp_last_step FROM accounts WHERE id = %s", (account_id,))
    return (row["totp_secret"], row["totp_last_step"]) if row else (None, None)


async def signup_open(db):
    """The administrator's switch, read at each use."""
    row = await db.fetchone("SELECT value FROM settings WHERE name = 'signup'")
    return bool(row) and row["value"] == "on"


async def set_signup(db, on):
    await db.execute("INSERT INTO settings (name, value) VALUES ('signup', %s) "
                     "ON DUPLICATE KEY UPDATE value = VALUES(value)", ("on" if on else "off",))


# Wrong second-factor codes of an account: a row of settings, "<first of the day>:<count>:<when the limit filled>".
DAY = 86400
FILLED_SHOWN = 7 * DAY   # how long the administrator is told that the limit filled


async def _wrong_codes(db, account_id):
    row = await db.fetchone("SELECT value FROM settings WHERE name = %s", ("totp_wrong_%d" % account_id,))
    return [int(part) for part in row["value"].split(":")] if row else [0, 0, 0]


async def wrong_codes_today(db, account_id, now):
    start, count, _ = await _wrong_codes(db, account_id)
    return count if now - start < DAY else 0


async def count_wrong_code(db, account_id, now):
    """Counts one and returns the day's count. The day starts at its first wrong code."""
    start, count, filled = await _wrong_codes(db, account_id)
    if now - start >= DAY:
        start, count = now, 0
    count += 1
    if count == limits.number("second_factor_day"):
        filled = now
    await db.execute("INSERT INTO settings (name, value) VALUES (%s, %s) "
                     "ON DUPLICATE KEY UPDATE value = VALUES(value)",
                     ("totp_wrong_%d" % account_id, "%d:%d:%d" % (start, count, filled)))
    return count


async def wrong_codes_filled(db, account_id, now):
    """When the day's limit last filled, if that is recent enough to tell; else 0."""
    filled = (await _wrong_codes(db, account_id))[2]
    return filled if filled and now - filled < FILLED_SHOWN else 0


async def tokens(db, account_id):
    return await db.fetch("SELECT id, name, created, last_used FROM app_tokens WHERE account_id = %s ORDER BY id",
                          (account_id,))


async def delete_token(db, account_id, token_id):
    return await db.execute("DELETE FROM app_tokens WHERE account_id = %s AND id = %s", (account_id, token_id))


# ---------------------------------------------------------------- automations

OWNED_REF = "EXISTS (SELECT 1 FROM devices d WHERE d.ref = t.ref AND d.account_id = %s)"


def _rule(row):
    """A row of automations with its body's members beside its columns."""
    if row is None:
        return None
    row.update(json.loads(row.pop("body")))
    row["enabled"] = bool(row["enabled"])
    row["armed"] = None if row["armed"] is None else bool(row["armed"])
    return row


async def automations(db, account_id, ref):
    rows = await db.fetch("SELECT * FROM automations WHERE account_id = %s AND ref = %s ORDER BY position, id",
                          (account_id, ref))
    return [_rule(r) for r in rows]


async def automation(db, account_id, ref, rule_id):
    return _rule(await db.fetchone("SELECT * FROM automations WHERE account_id = %s AND ref = %s AND id = %s",
                                   (account_id, ref, rule_id)))


async def count_automations(db, account_id):
    """(of the account, {ref: of that dongle})."""
    rows = await db.fetch("SELECT ref, COUNT(*) AS n FROM automations WHERE account_id = %s GROUP BY ref",
                          (account_id,))
    each = {r["ref"]: int(r["n"]) for r in rows}
    return sum(each.values()), each


def rule_body(rule):
    return json.dumps({k: rule[k] for k in ("trigger", "only_if", "actions", "notify")}, separators=(",", ":"))


async def add_automation(db, account_id, ref, rule):
    """At the end of the dongle's list. The dongle must be the account's (the caller has looked)."""
    row = await db.fetchone("SELECT COALESCE(MAX(position), 0) + 1 AS next FROM automations "
                            "WHERE account_id = %s AND ref = %s", (account_id, ref))
    return await db.insert(
        "INSERT INTO automations (account_id, ref, name, enabled, position, body) VALUES (%s, %s, %s, %s, %s, %s)",
        (account_id, ref, rule["name"], rule["enabled"], int(row["next"]), rule_body(rule)))


# The columns update_automation may set. The names go into the query, so only these are taken.
RULE_COLUMNS = ("name", "enabled", "body", "next_due", "last_date", "armed", "last_fired", "last_result",
                "recompute_from", "filter_event")


async def update_automation(db, account_id, rule_id, revision=None, **columns):
    """revision: only while the rule's mark for a new next time still has that revision. Returns the rows matched."""
    if not set(columns) <= set(RULE_COLUMNS):
        raise ValueError("not a column of automations")
    if "last_result" in columns:
        columns["last_result"] = columns["last_result"][:120]
    assignments = ", ".join(f"{name} = %s" for name in columns)
    sql = f"UPDATE automations SET {assignments} WHERE account_id = %s AND id = %s"
    args = [*columns.values(), account_id, rule_id]
    if revision is not None:
        sql += " AND recompute_rev = %s"
        args.append(revision)
    return await db.execute(sql, args)


async def delete_automation(db, account_id, ref, rule_id):
    return await db.execute("DELETE FROM automations WHERE account_id = %s AND ref = %s AND id = %s",
                            (account_id, ref, rule_id))


async def set_rule_position(db, account_id, ref, rule_id, position):
    return await db.execute("UPDATE automations SET position = %s WHERE account_id = %s AND ref = %s AND id = %s",
                            (position, account_id, ref, rule_id))


async def mark_reschedule(db, account_id, rule_id, after):
    """The rule's next time is to be computed again, from `after`; of two marks the earlier moment stays. Each change
    raises the revision."""
    await db.execute("UPDATE automations SET recompute_from = LEAST(COALESCE(recompute_from, %s), %s), "
                     "recompute_rev = recompute_rev + 1 WHERE account_id = %s AND id = %s",
                     (after, after, account_id, rule_id))


async def marked_rules(db, account_id, ref):
    rows = await db.fetch("SELECT * FROM automations WHERE account_id = %s AND ref = %s AND recompute_from IS NOT NULL "
                          "ORDER BY position, id", (account_id, ref))
    return [_rule(r) for r in rows]


async def pending(db, account_id, ref):
    """The waiting settings of one dongle of the account, oldest due first."""
    return await db.fetch(f"SELECT t.* FROM automation_pending t WHERE t.ref = %s AND {OWNED_REF} "
                          "ORDER BY t.due, t.position, t.field", (ref, account_id))


async def put_pending(db, account_id, ref, field, value, automation_id, due, position, only_power, step=None):
    """One waiting setting, in the place of any the dongle had for the field. value is its JSON."""
    await db.execute(
        "REPLACE INTO automation_pending (ref, field, value, automation_id, due, position, only_power, step) "
        "SELECT a.ref, %s, %s, a.id, %s, %s, %s, %s FROM automations a "
        "WHERE a.id = %s AND a.account_id = %s AND a.ref = %s",
        (field, value, due, position, only_power, step, automation_id, account_id, ref))


PENDING_COLUMNS = ("only_power", "sent_seq", "sent_at", "sends", "step", "step_at", "before_state", "observed_at")


async def update_pending(db, account_id, ref, field, due, **columns):
    """Changes the row of this field only while it still holds the value due at `due`."""
    if not set(columns) <= set(PENDING_COLUMNS):
        raise ValueError("not a column of automation_pending")
    assignments = ", ".join(f"t.{name} = %s" for name in columns)
    return await db.execute(
        f"UPDATE automation_pending t SET {assignments} WHERE t.ref = %s AND t.field = %s AND t.due = %s "
        f"AND {OWNED_REF}", (*columns.values(), ref, field, due, account_id))


async def delete_pending(db, account_id, ref, field, due=None, up_to=None):
    """The waiting setting of a field; with due only that one, with up_to only one due then or earlier."""
    sql = f"DELETE t FROM automation_pending t WHERE t.ref = %s AND t.field = %s AND {OWNED_REF}"
    args = [ref, field, account_id]
    if due is not None:
        sql += " AND t.due = %s"
        args.append(due)
    if up_to is not None:
        sql += " AND t.due <= %s"
        args.append(up_to)
    return await db.execute(sql, args)


async def delete_pending_of_rule(db, account_id, ref, rule_id):
    return await db.execute(
        f"DELETE t FROM automation_pending t WHERE t.ref = %s AND t.automation_id = %s AND {OWNED_REF}",
        (ref, rule_id, account_id))


async def delete_pending_of_account(db, account_id):
    return await db.execute(
        "DELETE FROM automation_pending WHERE ref IN (SELECT ref FROM devices WHERE account_id = %s)", (account_id,))


async def restart_rules_of_account(db, account_id):
    """After the account was disabled: next times are computed from now (nothing is caught up), room rules are new."""
    return await db.execute("UPDATE automations SET next_due = NULL, armed = NULL, recompute_from = NULL "
                            "WHERE account_id = %s", (account_id,))


# ---- for the engine alone, which serves every account

async def due_rules(db, now):
    rows = await db.fetch("SELECT * FROM automations WHERE enabled AND next_due <= %s ORDER BY next_due, position, id",
                          (now,))
    return [_rule(r) for r in rows]


async def unscheduled_rules(db):
    rows = await db.fetch("SELECT * FROM automations WHERE enabled AND next_due IS NULL ORDER BY id")
    return [_rule(r) for r in rows if r is not None]


async def next_due_time(db):
    row = await db.fetchone("SELECT MIN(next_due) AS at FROM automations WHERE enabled")
    return row["at"] if row else None


async def enabled_rules(db):
    rows = await db.fetch("SELECT * FROM automations WHERE enabled ORDER BY id")
    return [_rule(r) for r in rows]


async def note_clean_running(db, account_id, ref, at, longest):
    """The running clean of a dongle was reported at `at`: kept on its row. A report `longest` seconds or more after
    the clean was first seen is not of this clean."""
    return await db.execute(
        f"UPDATE automation_pending t SET t.observed_at = %s WHERE t.ref = %s AND t.field = 'self_clean' "
        f"AND t.step = 'running' AND %s - t.step_at < %s AND (t.observed_at IS NULL OR t.observed_at < %s) "
        f"AND {OWNED_REF}", (at, ref, at, longest, at, account_id))


async def pending_dongles(db):
    rows = await db.fetch("SELECT DISTINCT p.ref, d.account_id FROM automation_pending p "
                          "JOIN devices d ON d.ref = p.ref")
    return {r["ref"]: r["account_id"] for r in rows}


async def marked_dongles(db):
    """{ref: account id} of the dongles with a rule whose next time is to be computed again."""
    rows = await db.fetch("SELECT DISTINCT ref, account_id FROM automations WHERE recompute_from IS NOT NULL")
    return {r["ref"]: r["account_id"] for r in rows}


async def filter_events(db):
    """{ref: account id} of the dongles with a filter reminder that is not consumed yet."""
    rows = await db.fetch("SELECT s.ref, d.account_id FROM dongle_settings s JOIN devices d ON d.ref = s.ref "
                          "WHERE s.filter_event IS NOT NULL")
    return {r["ref"]: r["account_id"] for r in rows}


async def triggered_dongles(db):
    """{ref: account id} of the dongles with an enabled rule that a state can fire."""
    rows = await db.fetch("SELECT ref, account_id, body FROM automations WHERE enabled")
    return {r["ref"]: r["account_id"] for r in rows
            if json.loads(r["body"])["trigger"]["type"] in ("room", "clean")}


# ---------------------------------------------------------------- what the server keeps about a dongle

NO_SETTINGS = {"timezone": None, "latitude": None, "longitude": None, "caps": None, "run_seconds": 0,
               "filter_hours": None, "filter_told": False, "filter_event": None, "clean_seen": None, "switched_at": None,
               "manual": None, "paused_until": None}


def _place(row):
    for key in ("latitude", "longitude"):
        if row.get(key) is not None:
            row[key] = float(row[key])
    return row


async def dongle_settings(db, account_id, ref):
    row = await db.fetchone(f"SELECT t.* FROM dongle_settings t WHERE t.ref = %s AND {OWNED_REF}", (ref, account_id))
    if not row:
        return dict(NO_SETTINGS, ref=ref)
    row["filter_told"] = bool(row["filter_told"])
    row["run_seconds"] = int(row["run_seconds"])
    return _place(row)


SETTING_COLUMNS = ("timezone", "latitude", "longitude", "caps", "filter_hours", "filter_told", "run_seconds",
                   "filter_event", "clean_seen", "switched_at", "manual",
                   "paused_until")


async def set_dongle_settings(db, account_id, ref, **columns):
    if not set(columns) <= set(SETTING_COLUMNS):
        raise ValueError("not a column of dongle_settings")
    names = ", ".join(columns)
    marks = ", ".join("%s" for _ in columns)
    again = ", ".join(f"{name} = VALUES({name})" for name in columns)
    await db.execute(
        f"INSERT INTO dongle_settings (ref, {names}) SELECT d.ref, {marks} FROM devices d "
        f"WHERE d.ref = %s AND d.account_id = %s ON DUPLICATE KEY UPDATE {again}",
        (*columns.values(), ref, account_id))


async def paused_dongles(db):
    """The rows with a pause of automations, each with its account."""
    return await db.fetch("SELECT s.ref, d.account_id, s.paused_until FROM dongle_settings s "
                          "JOIN devices d ON d.ref = s.ref WHERE s.paused_until IS NOT NULL")


async def end_pause(db, ref, until):
    """The pause that ends at until is over. A later one is left as it is."""
    await db.execute("UPDATE dongle_settings SET paused_until = NULL WHERE ref = %s AND paused_until = %s",
                     (ref, until))


async def add_pause_notice(db, account_id, ref, event, text):
    """Keeps a pause's notice until it is stored for delivery, one an occurrence (event)."""
    await db.execute(
        "INSERT IGNORE INTO pause_notices (ref, event, text) SELECT d.ref, %s, %s FROM devices d "
        "WHERE d.ref = %s AND d.account_id = %s", (event, text, ref, account_id))


async def pause_notices(db):
    """The pauses' notices still to be stored for delivery, each with its account."""
    return await db.fetch("SELECT p.ref, d.account_id, p.event, p.text FROM pause_notices p "
                          "JOIN devices d ON d.ref = p.ref ORDER BY p.event")


async def take_pause_notice(db, account_id, ref, event):
    """Removes a pause's notice, in the transaction that stores it for delivery. False where it is not there any
    more."""
    return await db.execute(f"DELETE t FROM pause_notices t WHERE t.ref = %s AND t.event = %s AND {OWNED_REF}",
                            (ref, event, account_id)) > 0


async def add_run_seconds(db, account_id, ref, seconds):
    await db.execute(
        "INSERT INTO dongle_settings (ref, run_seconds) SELECT d.ref, %s FROM devices d "
        "WHERE d.ref = %s AND d.account_id = %s ON DUPLICATE KEY UPDATE run_seconds = run_seconds + VALUES(run_seconds)",
        (seconds, ref, account_id))


async def mark_filter_due(db, account_id, ref, now):
    """Where the run time has reached the filter interval and that is not told yet: told, and the event to consume."""
    await db.execute(
        f"UPDATE dongle_settings t SET t.filter_told = TRUE, t.filter_event = %s WHERE t.ref = %s "
        f"AND t.filter_hours > 0 AND NOT t.filter_told AND t.run_seconds >= t.filter_hours * 3600 AND {OWNED_REF}",
        (now, ref, account_id))


async def end_filter_event(db, account_id, ref, event):
    """False where the event is gone already, as after "I cleaned the filter"."""
    return await db.execute(f"UPDATE dongle_settings t SET t.filter_event = NULL WHERE t.ref = %s "
                            f"AND t.filter_event = %s AND {OWNED_REF}", (ref, event, account_id))


async def held_filter_event(db, account_id, ref):
    """The stored filter reminder, its row held until the transaction ends."""
    row = await db.fetchone(f"SELECT t.filter_event FROM dongle_settings t WHERE t.ref = %s AND {OWNED_REF} "
                            "FOR UPDATE", (ref, account_id))
    return row["filter_event"] if row else None


# ---------------------------------------------------------------- notices to be delivered

async def add_outbox(db, account_id, ref, event, text, channels, now):
    """A notice that is to be delivered, stored once an event of a dongle; None where that event has one. channels:
    a rule's own list, None for the account's switches. Returns the entry."""
    channels = None if channels is None else ",".join(channels)
    number = await db.insert("INSERT IGNORE INTO notice_outbox (account_id, ref, event, at, text, channels) "
                             "VALUES (%s, %s, %s, %s, %s, %s)", (account_id, ref, event, now, text[:200], channels))
    return {"id": number, "account_id": account_id, "ref": ref, "text": text[:200], "channels": channels} \
        if number else None


async def outbox(db):
    return await db.fetch("SELECT * FROM notice_outbox ORDER BY id")


async def outbox_entry(db, number):
    return await db.fetchone("SELECT * FROM notice_outbox WHERE id = %s", (number,))


async def set_outbox_done(db, number, done):
    """What is still to be delivered of an entry."""
    await db.execute("UPDATE notice_outbox SET done = %s WHERE id = %s", (",".join(sorted(done)), number))


async def delete_outbox(db, number):
    await db.execute("DELETE FROM notice_outbox WHERE id = %s", (number,))


async def time_settings(db, account_id):
    """The account's zone, place and notice switches, with the address a mail would go to."""
    row = await db.fetchone(
        "SELECT timezone, latitude, longitude, notify_web, notify_push, notify_mail, email, email_confirmed, "
        "disabled, deleting FROM accounts WHERE id = %s", (account_id,))
    if not row:
        return None
    for key in ("notify_web", "notify_push", "notify_mail", "email_confirmed", "disabled", "deleting"):
        row[key] = bool(row[key])
    return _place(row)


TIME_COLUMNS = ("timezone", "latitude", "longitude", "notify_web", "notify_push", "notify_mail")


async def set_time_settings(db, account_id, **columns):
    if not set(columns) <= set(TIME_COLUMNS):
        raise ValueError("not a setting")
    assignments = ", ".join(f"{name} = %s" for name in columns)
    return await db.execute(f"UPDATE accounts SET {assignments} WHERE id = %s", (*columns.values(), account_id))


# ---------------------------------------------------------------- website notices

NOTICE_DAYS = 30


async def add_notice(db, account_id, ref, text, now):
    number = await db.insert("INSERT INTO user_notices (account_id, at, ref, text) VALUES (%s, %s, %s, %s)",
                             (account_id, now, ref, text[:200]))
    # Only the newest are kept.
    await db.execute(
        "DELETE FROM user_notices WHERE account_id = %s AND id <= COALESCE((SELECT id FROM (SELECT id FROM "
        "user_notices WHERE account_id = %s ORDER BY id DESC LIMIT 1 OFFSET %s) AS older), 0)",
        (account_id, account_id, limits.number("notices_kept")))
    return number


async def notices(db, account_id, now):
    rows = await db.fetch("SELECT id, at, ref, text, seen FROM user_notices WHERE account_id = %s AND at > %s "
                          "ORDER BY id DESC", (account_id, now - NOTICE_DAYS * DAY))
    return [dict(r, seen=bool(r["seen"])) for r in rows]


async def see_notices(db, account_id, up_to):
    return await db.execute("UPDATE user_notices SET seen = TRUE WHERE account_id = %s AND id <= %s",
                            (account_id, up_to))


# ---------------------------------------------------------------- push subscriptions

async def push_subscription(db, account_id, subscription_id):
    return await db.fetchone("SELECT * FROM push_subscriptions WHERE account_id = %s AND id = %s",
                             (account_id, subscription_id))


async def push_subscriptions(db, account_id):
    return await db.fetch("SELECT * FROM push_subscriptions WHERE account_id = %s ORDER BY id", (account_id,))


async def _dormant_push(db, account_id, now):
    """The number of the account's oldest subscription whose sign-in has run out, purged yet or not, else None."""
    from msbweb import security       # it imports this module
    for row in await db.fetch("SELECT id, credential_hash FROM push_subscriptions WHERE account_id = %s ORDER BY id",
                              (account_id,)):
        if not (await security.credential_alive(db, "session", row["credential_hash"], now)
                or await security.credential_alive(db, "token", row["credential_hash"], now)):
            return row["id"]
    return None


async def save_push(db, account_id, credential, endpoint_hash, endpoint, p256dh, auth, now, enroll=False):
    """Stores a subscription. A new leave given on the device (enroll) creates one or moves it from another account;
    without it only a subscription this account already has is renewed. (its number, "") or (None, why not):
    "removed" where there is none to renew, "taken" where another account holds the address (and, with enroll, the keys
    are not the browser's own), "full" where the account has its devices. A device whose sign-in has run out makes room
    for a new one. Looked at and written in one transaction: the account's row is held, so its requests are counted one
    after the other, and one that loses the race for a new address reads the winner's row."""
    for attempt in range(1, 6):
        try:
            async with db.transaction() as tx:
                await tx.fetchone("SELECT id FROM accounts WHERE id = %s FOR UPDATE", (account_id,))
                held = await tx.fetchone("SELECT id, account_id, p256dh, auth FROM push_subscriptions "
                                         "WHERE endpoint_hash = %s FOR UPDATE", (endpoint_hash,))
                mine = held is not None and held["account_id"] == account_id
                if not enroll and not mine:
                    return None, "taken" if held else "removed"
                if held and not mine and not (hmac.compare_digest(held["p256dh"].encode(), p256dh.encode())
                                              and hmac.compare_digest(held["auth"].encode(), auth.encode())):
                    return None, "taken"
                if not mine:
                    count = await tx.fetch("SELECT id FROM push_subscriptions WHERE account_id = %s FOR UPDATE",
                                           (account_id,))
                    if len(count) >= limits.number("push_per_account"):
                        dormant = await _dormant_push(tx, account_id, now)
                        if dormant is None:
                            return None, "full"
                        await delete_push(tx, account_id, dormant)
                if held:
                    await tx.execute("UPDATE push_subscriptions SET account_id = %s, credential_hash = %s, "
                                     "p256dh = %s, auth = %s WHERE id = %s",
                                     (account_id, credential, p256dh, auth, held["id"]))
                    return held["id"], ""
                return await tx.insert(
                    "INSERT INTO push_subscriptions (account_id, credential_hash, endpoint_hash, endpoint, p256dh, "
                    "auth, created) VALUES (%s, %s, %s, %s, %s, %s, %s)",
                    (account_id, credential, endpoint_hash, endpoint, p256dh, auth, now)), ""
        except (Duplicate, *Unavailable) as error:
            # Another request took the address first, or the two blocked each other (1213): looked at again.
            if attempt == 5 or not (isinstance(error, Duplicate) or error.args[0] == 1213):
                raise


async def delete_push(db, account_id, subscription_id):
    return await db.execute("DELETE FROM push_subscriptions WHERE account_id = %s AND id = %s",
                            (account_id, subscription_id))


async def delete_push_of_credential(db, credential):
    """Signing out, or a session or app token that is removed, takes its subscriptions with it."""
    return await db.execute("DELETE FROM push_subscriptions WHERE credential_hash = %s", (credential,))
