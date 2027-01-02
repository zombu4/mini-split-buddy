# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The open web sockets of pages and apps: who watches which dongle, and what is pushed to them.

A socket is any object with "async send_json(value)" and "async close()". Ownership is checked again for every
message that goes out.

Nothing that pushes waits for a reader: each socket has its own bounded queue and a writer task. Of the documents that
show how a dongle is (state, caps, online) only the newest waits. A reader that takes nothing for SEND_TIMEOUT, or
whose queue fills, is closed.
"""
import asyncio
import collections
import logging

from msbweb import data, limits, security

log = logging.getLogger("msbweb.sockets")

SEND_TIMEOUT = 5
QUEUE_MAX = 200
REPLACEABLE = ("state", "caps", "online")


class _Socket:
    def __init__(self, ws, account_id, credential, kind, abort):
        self.ws, self.account_id, self.credential, self.kind, self.abort = ws, account_id, credential, kind, abort
        self.refs = set()
        self.queue = collections.OrderedDict()   # key -> message, in the order to be sent
        self.writer = None
        self.number = 0


class Hub:
    def __init__(self, db, store):
        self.db, self.store = db, store
        self._sockets = {}   # ws -> _Socket, in the order they were opened

    async def attach(self, ws, account_id, credential=None, kind="session", abort=None):
        """credential is the hash of the session or app token that opened it, kind "session" or "token". The 9th
        socket closes the oldest. abort() cuts the connection of a reader that takes nothing."""
        self._sockets[ws] = _Socket(ws, account_id, credential, kind, abort)
        own = [s for s in self._sockets.values() if s.account_id == account_id]
        oldest = own[:max(0, len(own) - limits.number("sockets_per_account"))]
        for socket in oldest:
            self._drop(socket)        # all are out of the count before the first wait
        for socket in oldest:
            await self._shut(socket)

    def detach(self, ws):
        socket = self._sockets.get(ws)
        if socket:
            self._drop(socket)

    async def watch(self, ws, ref):
        """Starts sending a dongle's documents. A dongle of another account answers like none. A dongle that the
        socket watches already is not sent or asked for again."""
        socket = self._sockets.get(ws)
        if socket is None or not isinstance(ref, str):
            return False
        if ref in socket.refs:
            return True
        row = await data.dongle(self.db, socket.account_id, ref)
        if not row:
            return False
        socket.refs.add(ref)
        for kind, value in (("online", self.store.online(row)), ("caps", self.store.caps(row)),
                            ("state", self.store.state(row))):
            if value is not None:
                self._queue(socket, {"type": kind, "dongle": ref, "data": value})
        await self.store.opened(row)
        return True

    def watched(self, ref):
        return any(ref in s.refs for s in self._sockets.values())

    def watches(self):
        return {(s.account_id, ref) for s in self._sockets.values() for ref in s.refs}

    def reply(self, ws, message):
        socket = self._sockets.get(ws)
        if socket:
            self._queue(socket, message)

    async def push(self, row, kind, value, current=None):
        """current(): asked after the wait for the database; False means the value has been overtaken."""
        for socket in list(self._sockets.values()):
            if row.ref in socket.refs and await data.dongle(self.db, socket.account_id, row.ref):
                if current and not current():
                    return
                self._queue(socket, {"type": kind, "dongle": row.ref, "data": value})

    async def push_account(self, account_id, kind, value):
        """Something about the account itself, to every socket it has open."""
        for socket in list(self._sockets.values()):
            if socket.account_id == account_id:
                self._queue(socket, {"type": kind, "data": value})

    async def settle(self):
        """Until every queue is written or its reader given up."""
        while writers := [s.writer for s in self._sockets.values() if s.writer]:
            await asyncio.wait(writers)

    def _queue(self, socket, message):
        if self._sockets.get(socket.ws) is not socket:
            return
        if message["type"] in REPLACEABLE:
            key = (message["type"], message.get("dongle"))
        else:
            socket.number += 1
            key = socket.number
        socket.queue[key] = message
        if len(socket.queue) > QUEUE_MAX:
            log.info("a socket that does not keep up is closed")
            self._drop(socket)
            self._abort(socket)
        elif socket.writer is None:
            socket.writer = asyncio.create_task(self._write(socket))

    async def _write(self, socket):
        try:
            while socket.queue:
                _, message = socket.queue.popitem(last=False)
                await asyncio.wait_for(socket.ws.send_json(message), SEND_TIMEOUT)
        except (ConnectionError, RuntimeError, asyncio.TimeoutError):
            socket.writer = None
            self._drop(socket)
            self._abort(socket)
            if not socket.abort:
                await self._shut(socket)
        finally:
            socket.writer = None

    def _drop(self, socket):
        """Out of the registry at once; what still waits for it is not sent."""
        self._sockets.pop(socket.ws, None)
        socket.queue.clear()
        if socket.writer and socket.writer is not asyncio.current_task():
            socket.writer.cancel()

    @staticmethod
    def _abort(socket):
        """A stuck reader would not take a closing frame either: the connection is cut."""
        if socket.abort:
            socket.abort()

    async def _shut(self, socket):
        try:
            await asyncio.wait_for(socket.ws.close(), SEND_TIMEOUT)
        except (ConnectionError, RuntimeError, asyncio.TimeoutError):
            log.info("a socket did not close cleanly")
            self._abort(socket)

    async def _close(self, socket):
        self._drop(socket)
        await self._shut(socket)

    async def removed(self, account_id, ref):
        """The old owner's sockets that watch the dongle are told and closed."""
        for socket in list(self._sockets.values()):
            if socket.account_id == account_id and ref in socket.refs:
                self._queue(socket, {"type": "removed", "dongle": ref, "data": None})
                if socket.writer:
                    await asyncio.wait([socket.writer])
                await self._close(socket)

    async def close_for(self, what):
        """An account (its id) or one dongle (its ref)."""
        for socket in list(self._sockets.values()):
            if socket.account_id == what or what in socket.refs:
                await self._close(socket)

    async def recheck(self):
        """Closes the sockets whose session or app token has run out, was removed or whose account is disabled."""
        for socket in list(self._sockets.values()):
            if socket.credential is not None \
                    and not await security.credential_alive(self.db, socket.kind, socket.credential):
                await self._close(socket)

    async def close_credential(self, credential):
        """Signing out or revoking a token closes what it opened."""
        for socket in list(self._sockets.values()):
            if socket.credential == credential:
                await self._close(socket)
