# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The life of a dongle's row and broker login: adding, removing, disabling, blocking, reconciling.

Every broker step takes the login name's lock and reads the row again by (account, ref) inside it, so a step made for
one account never touches what another has.
"""
import asyncio
import json
import logging
import re
import secrets
import time

from msbweb import data, limits, locks, security
from msbweb.broker import BrokerError
from msbweb.db import Unavailable

log = logging.getLogger("msbweb.devices")

_LOGIN = re.compile(r"[0-9a-f]{32}")
DAY = 86400


class TooMany(Exception):
    """A dongle limit is reached; the text says which."""


class LinkedElsewhere(Exception):
    """The dongle is linked to another account: only its owner or the administrator releases it."""


class Devices:
    def __init__(self, db, broker):
        self.db, self.broker = db, broker
        self.forget_listeners = []   # f(login, ref): drop cached state, pending commands, claim records
        self.removed_listeners = []  # async f(account_id, ref): tell and close the sockets that show the dongle
        self.account_listeners = []  # async f(account_id): close the account's sockets
        self.refuse_claims = None    # f(account_id): end the waiting claims of an account
        self._adding = asyncio.Lock()  # so two additions cannot both pass a count that leaves room for one
        self._timers = {}            # login -> task that ends a timed block
        self.unlink_wait = 1.0       # time the dongle gets to read "removed" before it is disconnected
        self.block_retry = 1.0       # first wait before an ended block is tried again; doubles up to 30 s
        self._reconciling = None     # the one reconcile pass of reconcile_soon()
        self._reconcile_again = False

    async def row_by_login(self, login):
        """For what arrives from the broker or from enrolment, where no account is given."""
        if not _LOGIN.fullmatch(login):
            return None
        row = await self.db.fetchone(f"SELECT {data.DEVICE_COLUMNS} FROM devices WHERE id = UNHEX(%s)", (login,))
        return data.device_from(row)

    async def all_linked(self):
        rows = await self.db.fetch(f"SELECT {data.DEVICE_COLUMNS} FROM devices WHERE state = 'linked'")
        return [data.device_from(r) for r in rows]

    def _forget(self, login, ref):
        timer = self._timers.pop(login, None)
        if timer and timer is not asyncio.current_task():
            timer.cancel()
        for listener in self.forget_listeners:
            listener(login, ref)

    async def _removed(self, account_id, ref):
        for listener in self.removed_listeners:
            await listener(account_id, ref)

    async def _account_closed(self, account_id):
        for listener in self.account_listeners:
            await listener(account_id)

    # ---------------------------------------------------------------- removal
    async def _retire(self, login):
        """A login name is given up: its client is switched off first, so that nothing of it can be published any
        more, then the online flag the broker keeps for it is cleared, and the client and role go last. Until then
        reconcile finds the name again, with a row or without one, and repeats all of it. Not used where the same
        dongle only gets a new password or client: its flag stays."""
        await self.broker.disable(login, ignore_missing=True)
        await self.broker.clear_online(login)
        await self.broker.delete_dongle(login)

    async def remove(self, account_id, ref, current=None):
        """Design 6.3. False if the account has no such dongle. current() is asked under the login's lock, where the
        request came from the dongle: False, and nothing is done, once the login it came with has been replaced."""
        first = await data.dongle_any_state(self.db, account_id, ref)
        if not first:
            return False
        async with locks.login(first.login):
            row = await data.dongle_any_state(self.db, account_id, ref)
            if not row or (current and not current()):
                return False
            was_linked = row.state == "linked"
            await data.set_dongle_state(self.db, account_id, ref, "removing")
            self._forget(row.login, ref)
            if was_linked:
                self.broker.publish(f"msb/d/{row.login}/down/link", json.dumps({"account": ""}))
                await asyncio.sleep(self.unlink_wait)
            await self._retire(row.login)
            await data.delete_dongle_row(self.db, account_id, ref)
            await self._removed(account_id, ref)
        return True

    # ---------------------------------------------------------------- adding
    async def move_and_add(self, login, secret_hex, account_id):
        """Design 6.4. The caller holds the account's lock. Returns the row's reference.

        A dongle linked to another account is never moved: LinkedElsewhere, before anything is asked of the broker or
        changed. A new link to the same account gives the broker login the new password in one request and only then
        changes the row, so a failed request leaves the old link as it was. A row of the same account without a working
        login keeps its ref, and so its rules: it is "needs_key" until a new login exists. Another account's "linked" or
        "needs_key" row is never removed here; only an unfinished addition or removal of it is, first, and only while
        the broker is connected."""
        async with self._adding, locks.login(login):
            old = await self.row_by_login(login)
            if old and old.account_id != account_id and old.state in ("linked", "needs_key"):
                raise LinkedElsewhere()
            others = await self.db.fetchone(
                "SELECT COUNT(*) AS total, COALESCE(SUM(account_id = %s), 0) AS own FROM devices "
                "WHERE id <> UNHEX(%s)", (account_id, login))
            if int(others["own"]) >= limits.number("dongles_per_account"):
                raise TooMany("this account has 20 dongles; remove one first")
            if int(others["total"]) >= limits.number("dongles_per_server"):
                raise TooMany("this server has no room for another dongle")
            name = ""
            if old:
                if old.account_id == account_id:
                    name = old.name
                if old.state == "linked" and await self.broker.set_password(login, secret_hex):
                    await self._linked_again(old)
                    return old.ref
                if not self.broker.connected.is_set():
                    raise BrokerError("broker not connected")
                if old.account_id == account_id and old.state in ("linked", "needs_key"):
                    await self._new_login(old, secret_hex)
                    return old.ref
                await data.set_dongle_state(self.db, old.account_id, old.ref, "removing")
                self._forget(login, old.ref)
                await self._retire(login)
                await data.delete_dongle_row(self.db, old.account_id, old.ref)
                await self._removed(old.account_id, old.ref)
            ref = secrets.token_hex(8)
            await self._insert(self.db, login, ref, account_id, "adding", name)
            try:
                await self.broker.add_dongle(login, secret_hex)
            except BrokerError:
                try:
                    await self._retire(login)
                    await data.delete_dongle_row(self.db, account_id, ref)
                except BrokerError:
                    log.warning("half added dongle left for the next reconcile")
                raise
            async with self.db.transaction() as tx:
                await data.set_dongle_state(tx, account_id, ref, "linked")
                await self._has_dongle(tx, account_id)
        return ref

    @staticmethod
    async def _insert(db, login, ref, account_id, state, name=""):
        await db.execute(
            "INSERT INTO devices (id, ref, account_id, state, name, created) "
            "VALUES (UNHEX(%s), %s, %s, %s, %s, %s)", (login, ref, account_id, state, name, int(time.time())))

    @staticmethod
    async def _has_dongle(db, account_id):
        """In the transaction that links a dongle: a sign-up's account is nobody's leftover any more."""
        await db.execute("UPDATE accounts SET signup_pending = FALSE WHERE id = %s", (account_id,))

    async def _new_login(self, old, secret_hex):
        """A new broker login for a row that has none that works. The row and its ref stay, and with them the dongle's
        rules and settings. It never passes through "adding" or "removing", which a failure or a restart would end in
        its removal: a stop between the steps leaves it "needs_key"."""
        await data.set_dongle_state(self.db, old.account_id, old.ref, "needs_key")
        self._forget(old.login, old.ref)
        await self.broker.delete_dongle(old.login)
        await self.broker.add_dongle(old.login, secret_hex)
        async with self.db.transaction() as tx:
            await data.set_dongle_state(tx, old.account_id, old.ref, "linked")
            await data.set_block(tx, old.account_id, old.ref, None, False, None, None)
            await self._has_dongle(tx, old.account_id)

    async def _linked_again(self, old):
        """The rest of a new link to the same account: as after a new row, nothing blocks it."""
        if old.blocked():
            await self.broker.enable(old.login)
        self._forget(old.login, old.ref)
        await data.set_block(self.db, old.account_id, old.ref, None, False, None, None)

    async def stop(self):
        for task in list(self._timers.values()):
            task.cancel()
        await asyncio.gather(*self._timers.values(), return_exceptions=True)
        self._timers.clear()

    # ---------------------------------------------------------------- the broker's on/off state
    async def _apply_state(self, account_id, ref, client_known=True):
        """The broker login of one linked row is switched on or off as the database says now. The caller holds the
        account's lock; the login name's lock is taken here and everything is read inside it. True where done."""
        first = await data.dongle_any_state(self.db, account_id, ref)
        if not first:
            return False
        async with locks.login(first.login):
            row = await data.dongle_any_state(self.db, account_id, ref)
            if not row or row.state != "linked":
                return False
            account = await data.account(self.db, account_id)
            if not account or account["disabled"] or account["deleting"] or row.blocked():
                await self.broker.disable(row.login)
            else:
                await self.broker.enable(row.login)
        return True

    async def apply_state(self, account_id, ref):
        async with locks.account(account_id):
            return await self._apply_state(account_id, ref)

    # ---------------------------------------------------------------- accounts
    async def disable_account(self, account_id):
        async with locks.account(account_id):
            # One transaction: a sign-in that is being handed out ends with the rest (security.issuing).
            async with self.db.transaction() as tx:
                await tx.execute("UPDATE accounts SET disabled = TRUE WHERE id = %s", (account_id,))
                await security.end_sessions_and_tokens(tx, account_id)
                # Waiting settings of a disabled account are not sent, and not caught up later.
                await data.delete_pending_of_account(tx, account_id)
            self.refuse_claims(account_id)
        await self._account_closed(account_id)
        for device in await data.dongles_all(self.db, account_id):
            await self.apply_state(account_id, device.ref)

    async def enable_account(self, account_id):
        async with locks.account(account_id):
            await data.restart_rules_of_account(self.db, account_id)
            await self.db.execute("UPDATE accounts SET disabled = FALSE WHERE id = %s AND NOT deleting",
                                  (account_id,))
            for device in await data.dongles_all(self.db, account_id):
                await self._apply_state(account_id, device.ref)

    async def delete_account(self, account_id):
        # At once, not only under the lock: a binding that holds it right now must not link a dongle any more.
        self.refuse_claims(account_id)
        async with locks.account(account_id):
            await self.db.execute("UPDATE accounts SET deleting = TRUE WHERE id = %s", (account_id,))
            self.refuse_claims(account_id)
        await self._account_closed(account_id)
        for device in await data.dongles_all(self.db, account_id):
            await self.remove(account_id, device.ref)
        # Sessions, app tokens and mail tokens go with the row (foreign keys cascade).
        await self.db.execute("DELETE FROM accounts WHERE id = %s", (account_id,))

    async def finish_deleting(self):
        for row in await self.db.fetch("SELECT id FROM accounts WHERE deleting"):
            await self.delete_account(row["id"])

    # ---------------------------------------------------------------- blocks
    async def block(self, login, current=None):
        """A dongle that floods: 15 minutes, and the third time within 24 hours until somebody unblocks it. current()
        is asked under the login's lock: False, and nothing is done, once the login that flooded has been replaced."""
        first = await self.row_by_login(login)
        if not first:
            return
        async with locks.login(login):
            row = await data.dongle_any_state(self.db, first.account_id, first.ref)
            if not row or row.state != "linked" or row.blocked() or (current and not current()):
                return
            now = int(time.time())
            standing = row.prev_block is not None and now - row.prev_block < DAY
            until = None if standing else now + limits.number("flood_block_seconds")
            await data.set_block(self.db, row.account_id, row.ref, until, standing, now, row.last_block)
            await self.broker.disable(login)
            if until is not None:
                self._set_timer(login, row.account_id, row.ref, until)

    def _set_timer(self, login, account_id, ref, until):
        old = self._timers.pop(login, None)
        if old:
            old.cancel()
        self._timers[login] = asyncio.create_task(self._end_block(login, account_id, ref, until))

    async def _end_block(self, login, account_id, ref, until):
        await asyncio.sleep(max(0.0, until - time.time()))
        wait = self.block_retry
        try:
            while True:
                try:
                    await self.apply_state(account_id, ref)      # reads block and account anew at every try
                    return
                except (BrokerError, *Unavailable) as error:
                    log.warning("a block could not be ended now (%s), trying again", error.__class__.__name__)
                    await asyncio.sleep(wait)
                    wait = min(wait * 2, 30.0)
        finally:
            if self._timers.get(login) is asyncio.current_task():
                del self._timers[login]

    async def resume_blocks(self):
        """At start: the timers of running blocks are set again; reconcile() ends those that are over."""
        rows = await self.db.fetch("SELECT LOWER(HEX(id)) AS login, ref, account_id, blocked_until FROM devices "
                                   "WHERE NOT standing_block AND blocked_until > %s", (int(time.time()),))
        for row in rows:
            self._set_timer(row["login"], row["account_id"], row["ref"], row["blocked_until"])

    async def unblock(self, account_id, ref):
        """By the owner (account_id) or the administrator (None). False if that dongle is not blocked."""
        if account_id is None:
            row = await self.db.fetchone("SELECT account_id FROM devices WHERE ref = %s", (ref,))
            if not row:
                return False
            account_id = row["account_id"]
        first = await data.dongle_any_state(self.db, account_id, ref)
        if not first:
            return False
        async with locks.login(first.login):
            row = await data.dongle_any_state(self.db, account_id, ref)
            if not row or not row.blocked():
                return False
            await data.set_block(self.db, account_id, ref, None, False, None, None)
            timer = self._timers.pop(row.login, None)
            if timer:
                timer.cancel()
        await self.apply_state(account_id, ref)
        return True

    # ---------------------------------------------------------------- reconcile
    def reconcile_soon(self, spawn):
        """One pass at a time: asked again while one runs, it runs once more after it. spawn(coroutine) -> task."""
        self._reconcile_again = True
        if self._reconciling and not self._reconciling.done():
            return

        async def passes():
            while self._reconcile_again:
                self._reconcile_again = False
                await self.reconcile()

        self._reconciling = spawn(passes())

    async def reconcile(self, wait=1.0):
        """Brings database and broker into step, trying until both answer (the server may just have restarted)."""
        while True:
            try:
                await self.db.connect()
                await self.broker.connected.wait()
                await self._reconcile()
                return
            except (BrokerError, *Unavailable) as error:
                log.warning("reconcile: %s, next try in %.0f s", error.__class__.__name__, wait)
                await asyncio.sleep(wait)
                wait = min(wait * 2, 30.0)

    async def _reconcile(self):
        # Half finished removals and additions. The state is read again inside the lock: a running step holds it.
        for found in await self.db.fetch("SELECT LOWER(HEX(id)) AS login FROM devices "
                                         "WHERE state IN ('removing','adding')"):
            login = found["login"]
            async with locks.login(login):
                row = await self.row_by_login(login)
                if row and row.state in ("removing", "adding"):
                    await self._retire(login)
                    await data.delete_dongle_row(self.db, row.account_id, row.ref)
        clients = set(await self.broker.list_clients())
        roles = set(await self.broker.list_roles())
        # Broker clients and roles without a row.
        strays = {c for c in clients if _LOGIN.fullmatch(c)}
        strays |= {r[2:] for r in roles if r.startswith("d-") and _LOGIN.fullmatch(r[2:])}
        for login in strays:
            async with locks.login(login):
                if not await self.row_by_login(login):
                    await self._retire(login)
        # Rows whose client is missing need a new key; every other one gets the on/off state the database says at the
        # moment it is applied.
        for device in await self.all_linked():
            if device.login not in clients:
                async with locks.login(device.login):
                    row = await self.row_by_login(device.login)
                    if not row or row.state != "linked":
                        continue
                    # Added while the list was read: ask again before giving the row up.
                    if row.login not in set(await self.broker.list_clients()):
                        await data.set_dongle_state(self.db, row.account_id, row.ref, "needs_key")
                        continue
            await self.apply_state(device.account_id, device.ref)
