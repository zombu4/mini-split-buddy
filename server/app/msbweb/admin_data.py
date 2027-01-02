# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""What the administrator's routes may read: accounts, counts, blocks and the audit list.

No query here reads a dongle's name, login name or state, so no route of the administrator can show them.
"""
import time

# One account with the number of its dongles and how many of them are blocked now.
_ACCOUNT = ("SELECT a.id, a.username AS user, a.email, a.email_confirmed AS confirmed, a.disabled, "
            "a.is_admin AS admin, a.created, a.last_signin AS last_sign_in, "
            "COUNT(d.ref) AS dongles, "
            "COALESCE(SUM(d.standing_block OR COALESCE(d.blocked_until, 0) > %s), 0) AS blocked "
            "FROM accounts a LEFT JOIN devices d ON d.account_id = a.id ")


def _account(row):
    for key in ("confirmed", "disabled", "admin"):
        row[key] = bool(row[key])
    row["dongles"], row["blocked"] = int(row["dongles"]), int(row["blocked"])
    return row


async def accounts_after(db, after_id, limit=50):
    rows = await db.fetch(_ACCOUNT + "WHERE a.id > %s GROUP BY a.id ORDER BY a.id LIMIT %s",
                          (int(time.time()), after_id, limit))
    return [_account(r) for r in rows]


async def account_row(db, account_id):
    row = await db.fetchone(_ACCOUNT + "WHERE a.id = %s GROUP BY a.id", (int(time.time()), account_id))
    return _account(row) if row else None


async def blocked(db):
    """Blocked dongles by reference and account; "until" is None for a standing block."""
    rows = await db.fetch("SELECT ref, account_id AS account, blocked_until, standing_block "
                          "FROM devices WHERE standing_block OR blocked_until > %s ORDER BY ref",
                          (int(time.time()),))
    return [{"ref": r["ref"], "account": r["account"],
             "until": None if r["standing_block"] else r["blocked_until"]} for r in rows]


async def audit_before(db, before_id, limit=50):
    """Audit rows newest first. before_id None starts at the newest."""
    sql = ("SELECT id, time, admin_id, admin_user AS admin, action, target_id, target_user AS target, dongles, "
           "address FROM audit ")
    if before_id is None:
        return await db.fetch(sql + "ORDER BY id DESC LIMIT %s", (limit,))
    return await db.fetch(sql + "WHERE id < %s ORDER BY id DESC LIMIT %s", (before_id, limit))


async def add_audit(db, admin, action, target, dongles, address):
    """admin and target are dicts with "id" and "user"."""
    await db.execute("INSERT INTO audit (time, admin_id, admin_user, action, target_id, target_user, dongles, "
                     "address) VALUES (%s, %s, %s, %s, %s, %s, %s, %s)",
                     (int(time.time()), admin["id"], admin["user"], action, target["id"], target["user"],
                      dongles, address[:45]))
