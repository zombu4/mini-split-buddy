# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Commands to a dongle and their results (design 7.5, 9.3). Nothing is queued for a dongle that is offline by this
class; automations keep their own pending table (automations.py)."""
import asyncio
import json
import secrets
import time
from dataclasses import dataclass

from msbweb import data, limits, locks
from msbweb.broker import BrokerError

MAX_PAYLOAD = 384   # bytes the dongle takes on down/cmd
MAX_FIELDS = 64     # members apiParseObject takes on the dongle, "ref" included
TIMEOUT = 10.0


@dataclass
class _Pending:
    login: str
    future: asyncio.Future


class Commands:
    def __init__(self, db, broker, store):
        self.db, self.broker, self.store = db, broker, store
        self.bucket = limits.new("commands_account")
        self.timeout = TIMEOUT
        self._pending = {}   # ref of the command -> _Pending
        self.published = {}  # ref of the dongle -> Store.stamp() taken as its last command left

    async def send(self, account_id, ref, fields):
        """Returns (HTTP status, body) of one command a person made."""
        return await self._send(account_id, ref, fields, self.bucket)

    async def send_automatic(self, account_id, ref, fields):
        """The same command with the same ownership, size, lock and result steps, for an automation: it does not use up
        the account's own allowance (the automations have their own limits)."""
        return await self._send(account_id, ref, fields, None)

    @staticmethod
    def wire(command, fields):
        """(payload, None) of the message as it goes to the dongle, or (None, (status, body)) where there can be none:
        judged before anything is recorded of it."""
        if (not isinstance(fields, dict) or not fields or "ref" in fields or len(fields) >= MAX_FIELDS
                or not all(type(v) in (str, int, float, bool) for v in fields.values())):
            return None, (400, {"error": "bad command"})
        try:
            payload = json.dumps({"ref": command, **fields}, separators=(",", ":"), ensure_ascii=False,
                                 allow_nan=False).encode("utf-8")
        except ValueError:      # NaN, an infinite number or half a surrogate pair: nothing the dongle could read
            return None, (400, {"error": "bad command"})
        if len(payload) > MAX_PAYLOAD:
            return None, (413, {"error": "command too long"})
        return payload, None

    async def _send(self, account_id, ref, fields, bucket):
        row = await data.dongle(self.db, account_id, ref)
        if not row:
            return 404, {"error": "not found"}
        command = secrets.token_hex(8)
        payload, refusal = self.wire(command, fields)
        if refusal:
            return refusal
        if bucket is not None and not bucket.allow(account_id, time.monotonic()):
            return 429, {"error": "too many commands, wait a moment"}
        async with locks.login(row.login):
            current = await data.dongle(self.db, account_id, ref)
            if not current or current.state != "linked":
                return 404, {"error": "not found"}
            if not self.store.online(current):
                return 409, {"error": "offline"}
            pending = _Pending(current.login, asyncio.get_running_loop().create_future())
            self._pending[command] = pending
            try:
                self.broker.publish(f"msb/d/{current.login}/down/cmd", payload)
            except BrokerError:
                del self._pending[command]
                return 503, {"error": "offline"}
            # Taken as soon as the command has left, with no wait in between: only a report received later answers it.
            self.published[ref] = self.store.stamp()
        try:
            return await asyncio.wait_for(pending.future, self.timeout)
        except asyncio.TimeoutError:
            return 504, {"error": "no answer"}
        finally:
            self._pending.pop(command, None)

    def result(self, login, document):
        """up/result. Taken only on the topic of the very dongle the command went to."""
        command = document.get("ref")
        pending = self._pending.get(command) if isinstance(command, str) else None
        if pending is None or pending.login != login or pending.future.done():
            return
        status = document.get("status")
        if type(status) is not int or not 200 <= status <= 599:
            return
        body = {k: document[k] for k in ("seq", "error", "applied") if k in document}
        if status == 200:
            body = {"queued": True, **body}
        pending.future.set_result((status, body))

    def offline(self, login, ref=None):
        """The dongle went away or its row is being removed: its commands get "no answer"."""
        for pending in self._pending.values():
            if pending.login == login and not pending.future.done():
                pending.future.set_result((504, {"error": "no answer"}))
