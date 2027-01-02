# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""What dongles send, and what the web app tells them on its own (design 7.5).

Only the latest state and capabilities of each dongle are kept, in memory.
"""
import asyncio
import collections
import json
import logging
import re
import time

from msbweb import data, limits, locks
from msbweb.broker import BrokerError
from msbweb.db import Unavailable

log = logging.getLogger("msbweb.messages")

_TOPIC = re.compile(r"msb/d/([0-9a-f]{32})/up/(online|hello|caps|state|result|unlink)")
WATCH_SECONDS = 60
WATCH_REPEAT = 30
HELLO_PER_SECOND = 10
WORKERS = 4              # of the intake; a dongle's messages always go to the same one, so they stay in order
QUEUE_MAX = 10000        # messages waiting, all workers together
RETRY_MAX = 30           # seconds: the longest wait before a question that could not be sent is tried again


class _Presence:
    """The presence messages of a dongle that came to a full queue: one entry, the last of that dongle in it."""

    def __init__(self, login):
        self.login, self.items = login, []      # (payload, session, stamp, generation) of each kept

    def add(self, payload, session, stamp, generation):
        """The newest counts; an "offline" before an "online" is kept, as it ends a connection. Each keeps what it
        came with, so that one of a former login is not taken for one of the new."""
        item = (payload, session, stamp, generation)
        self.items = [item] if payload == b"0" else [i for i in self.items if i[0] == b"0"] + [item]


class Store:
    def __init__(self, db, broker, devices, clock=time.monotonic):
        self.db, self.broker, self.devices, self.clock = db, broker, devices, clock
        self.hub = None          # sockets.Hub
        self.commands = None     # commands.Commands
        self.automations = None  # automations.Automations: told of each message, never waited for
        self._states, self._caps, self._online = {}, {}, {}   # by login
        self._kept = {}          # ref -> account id, of the dongles the server watches for itself
        self._minute = {}        # login -> [start of the minute, messages in it]
        self._queues = []
        self._workers = []
        self._tasks = set()
        self.hello_interval = 1 / HELLO_PER_SECOND
        self.session = 0         # the broker session; what arrived in an earlier one says nothing about now
        self._generations = {}   # login -> counts the credentials that ended; what came with one of them is void
        self._ask = collections.OrderedDict()    # login -> its row or None: still to be asked for its documents
        self.retry_wait = 1.0    # first wait before a failed question is tried again; doubles up to RETRY_MAX
        self._turns = {}         # login -> counts the changes of what is known of its presence
        self._probed = set()     # logins asked for their documents in this broker session
        self.dropped = 0         # messages lost to a full queue
        self._late = {}          # login -> its _Presence that is still the last of it in the queue
        self._rows = {}          # login -> the row of a dongle shown as online
        self._sweep = None       # the one pass of hello_all
        self.held_back = lambda: False   # True while nothing may be changed (an upgrade is being checked)

    # ---------------------------------------------------------------- what is known
    def state(self, row):
        return self._states.get(row.login)

    def caps(self, row):
        return self._caps.get(row.login)

    def online(self, row):
        return self._online.get(row.login, False)

    def forget(self, login, ref=None):
        for table in (self._states, self._caps, self._online, self._rows):
            table.pop(login, None)
        self._probed.discard(login)
        self._ask.pop(login, None)
        self._kept.pop(ref, None)
        self._turn(login)

    def stamp(self):
        """The next number of the order in which reports are received and commands leave."""
        return self.broker.stamp()

    def credentials_changed(self, login):
        """The broker login of that name was given a new password or removed: what is still on its way from the
        former one counts no more."""
        self._generations[login] = self._generations.get(login, 0) + 1
        self._minute.pop(login, None)    # what the former one sent does not count against the new one

    def _turn(self, login):
        """What was known of the dongle's presence changed: anything still under way for the former is stale."""
        self._turns[login] = turn = self._turns.get(login, 0) + 1
        return turn

    # ---------------------------------------------------------------- intake
    def start(self):
        """The messages of one dongle are handled one after the other, in the order they came."""
        self._queues = [asyncio.Queue() for _ in range(WORKERS)]
        self._workers = [asyncio.create_task(self._work(queue)) for queue in self._queues]
        self.broker.on_message(self.receive)
        self.broker.on_connected(self.connected)
        self.broker.on_disconnected(self.disconnected)
        self.broker.on_credentials(self.credentials_changed)

    def queued(self):
        return sum(queue.qsize() for queue in self._queues)

    # ---------------------------------------------------------------- the broker session
    def connected(self):
        """One sweep for each broker session."""
        self._end_sweep()
        self._probed.clear()
        self._ask.clear()
        self._sweep = self.spawn(self.hello_all())

    def disconnected(self):
        """What a dongle does while the broker is away is not heard (an earlier firmware's will is not retained, and a
        retained flag is only a hint): nobody counts as online until it has been heard again."""
        self.session += 1
        self._end_sweep()
        self._probed.clear()
        self._ask.clear()
        for login, online in list(self._online.items()):
            row = self._rows.get(login)
            if not online or not row:
                continue
            self._online[login] = False
            turn = self._turn(login)
            self.commands.offline(login)
            if self.automations:
                self.automations.on_online(row, False)
            self.spawn(self._guard(self._push(row, "online", False,
                                              lambda login=login, turn=turn: self._turns.get(login) == turn)))

    def _end_sweep(self):
        if self._sweep:
            self._sweep.cancel()
            self._sweep = None

    async def stop(self):
        for task in (*self._workers, *self._tasks):
            task.cancel()

    def spawn(self, coroutine):
        task = asyncio.create_task(coroutine)
        self._tasks.add(task)
        task.add_done_callback(self._tasks.discard)
        return task

    def receive(self, topic, payload, retain=False, stamp=None):
        """The rate limits, before anything is read or queried. A retained message is one the broker kept from an
        earlier time: only the online flag is kept by a dongle, and it is no more than a hint to ask that dongle.
        Anything else replayed is dropped here, before it can do anything."""
        match = _TOPIC.fullmatch(topic)
        if not match:
            return
        login, kind = match.groups()
        if retain:
            if kind == "online" and payload in (b"0", b"1"):
                self._hint(login)
            return
        now = self.clock()
        window = self._minute.get(login)
        if window is None or now - window[0] >= 60:
            window = self._minute[login] = [now, 0]
        window[1] += 1
        if window[1] == limits.number("messages_flood"):
            generation = self._generations.get(login, 0)
            self.spawn(self._guard(self.devices.block(login, lambda: not self._replaced(login, generation))))
        if window[1] > limits.number("messages_per_minute"):
            return
        # Empty is the server's own clearing of a retained flag; nothing else than "0" and "1" says anything.
        if kind == "online" and payload not in (b"0", b"1"):
            return
        if kind == "result":
            # A person waits for it, and only the command of this very login takes it: it does not queue behind the
            # reports of every other dongle.
            document = self._object(payload)
            if document is not None:
                self.commands.result(login, document)
            return
        full = self.queued() >= QUEUE_MAX
        if full and kind != "online":
            self.dropped += 1
            log.warning("message queue full, a message is dropped")
            return
        queue = self._queues[int(login[:8], 16) % WORKERS]
        stamp = self.stamp() if stamp is None else stamp
        if full:
            # A dongle that went away sends nothing later that would repair what is shown: never dropped. Each dongle
            # has at most one such entry at the end of its messages, so the queue stays bounded.
            held = self._late.get(login)
            if held is None:
                held = self._late[login] = _Presence(login)
                queue.put_nowait(held)
            held.add(payload, self.session, stamp, self._generations.get(login, 0))
            return
        self._late.pop(login, None)
        queue.put_nowait((self.session, login, kind, payload, stamp, self._generations.get(login, 0), now))

    def _hint(self, login):
        """One question at most to a dongle in a broker session. The sweep of the session asks every linked dongle; a
        hint for one it does not know of joins its queue, which is sent at the same pace."""
        if self._sweep is None or login in self._probed or login in self._ask or self._online.get(login):
            return
        self._ask[login] = None
        if self._sweep.done():
            self._sweep = self.spawn(self._ask_queued())

    async def _guard(self, coroutine):
        try:
            await coroutine
        except (BrokerError, *Unavailable) as error:
            log.warning("broker or database step failed: %s", error.__class__.__name__)

    async def _work(self, queue):
        while True:
            entry = await queue.get()
            while self.held_back():
                await asyncio.sleep(0.5)
            if isinstance(entry, _Presence):
                if self._late.get(entry.login) is entry:
                    del self._late[entry.login]
                messages = [(session, entry.login, "online", p, stamp, generation, None)
                            for p, session, stamp, generation in entry.items]
            else:
                messages = [entry]
            try:
                for session, login, kind, payload, stamp, generation, received in messages:
                    try:
                        await self.on_message(f"msb/d/{login}/up/{kind}", payload, session, stamp, generation,
                                              received)
                    except (BrokerError, *Unavailable) as error:
                        log.warning("message not handled: %s", error.__class__.__name__)
                    except Exception:
                        log.exception("message not handled")
            finally:
                queue.task_done()

    async def drain(self):
        for queue in self._queues:
            await queue.join()

    def _stale(self, session):
        return session is not None and session != self.session

    def _replaced(self, login, generation):
        return generation is not None and generation != self._generations.get(login, 0)

    async def on_message(self, topic, payload, session=None, stamp=None, generation=None, received=None):
        match = _TOPIC.fullmatch(topic)
        if not match:
            return
        login, kind = match.groups()
        row = await self.devices.row_by_login(login)
        # Messages of a name are taken only while its row is being added or is linked (design 9.3), and only while
        # the credential they were sent with is still the name's.
        if not row or row.state not in ("linked", "adding") or self._replaced(login, generation):
            return

        def stale():
            return self._stale(session) or self._replaced(login, generation)

        # "Forget" on the dongle's page and an "offline" stay true; the rest of an earlier session is no evidence.
        if self._stale(session) and kind != "unlink" and not (kind == "online" and payload != b"1"):
            return
        if kind == "online":
            if payload in (b"0", b"1"):
                await self._on_online(row, payload == b"1", stale, generation)
            return
        document = self._object(payload)
        if document is None:
            return
        if kind == "hello":
            await self._on_hello(row, document, stale, generation)
        elif kind == "caps":
            self._caps[login] = document
            if self.automations:
                self.automations.on_caps(row, document)
            await self._push(row, "caps", document, lambda: not stale())
        elif kind == "state":
            self._states[login] = document
            if not self._online.get(login):
                await self._set_online(row, True, stale, generation)
                # The broker may have been lost, or the row removed, while the time was written.
                if stale() or not self._online.get(login):
                    return
            if self.automations:
                self.automations.on_state(row, document, stamp, received)
                # Kept on the ordered path, so that a stop right after this report does not lose it.
                await self.automations.persist(row.ref)
            if stale():
                return
            await self._push(row, "state", document, lambda: not stale())
        elif kind == "unlink":
            # "Forget" on the dongle's page: it leaves the account. It takes a second, so not in this queue.
            self.spawn(self._guard(self.devices.remove(row.account_id, row.ref,
                                                       lambda: not self._replaced(login, generation))))

    @staticmethod
    def _object(payload):
        try:
            value = json.loads(payload.decode("utf-8"))
        except (UnicodeDecodeError, ValueError, RecursionError):
            return None
        return value if isinstance(value, dict) else None

    async def _push(self, row, kind, value, current=None):
        if self.hub:
            await self.hub.push(row, kind, value, current)

    async def _set_online(self, row, online, stale, generation):
        """False, and nothing is done, where the message is void by the time the login's lock is free. The lock is the
        one a new password is given under, so nothing of a former login is written after it."""
        async with locks.login(row.login):
            if self._replaced(row.login, generation) or (online and stale()):
                return False
            self._online[row.login] = online
            self._rows[row.login] = row
            turn = self._turn(row.login)
            if self.automations:
                self.automations.on_online(row, online)
            await data.set_last_seen(self.db, row.account_id, row.ref, int(time.time()))
        # A later change has its own notice: this one must not follow it.
        await self._push(row, "online", online, lambda: self._turns.get(row.login) == turn)
        return True

    async def _on_online(self, row, online, stale, generation):
        if not await self._set_online(row, online, stale, generation):
            return
        if not online:
            self.commands.offline(row.login)
        elif not stale():
            await self.greet(row)

    async def _on_hello(self, row, document, stale, generation):
        firmware, protocol, name = document.get("fw"), document.get("proto"), document.get("name")
        async with locks.login(row.login):
            if self._replaced(row.login, generation):
                return
            await data.set_hello(
                self.db, row.account_id, row.ref,
                firmware[:32] if isinstance(firmware, str) else "",
                protocol if type(protocol) is int and 0 <= protocol < 1000 else 0,
                "".join(c for c in name if c.isprintable())[:32] if isinstance(name, str) else "")
        if stale():        # the broker was lost, or the login replaced, while the row was written
            return
        if not self._online.get(row.login):
            await self._set_online(row, True, stale, generation)
            if stale():
                return
        await self.greet(row)

    # ---------------------------------------------------------------- down/
    async def _publish(self, row, kind, document):
        """One down/ message, under the login's lock, only while the row is still there and linked."""
        async with locks.login(row.login):
            current = await data.dongle_any_state(self.db, row.account_id, row.ref)
            if not current or current.state != "linked":
                return False
            if callable(document):
                document = await document(current)
            self.broker.publish(f"msb/d/{current.login}/down/{kind}", json.dumps(document, separators=(",", ":")))
            return True

    async def greet(self, row):
        """down/link, and down/watch while somebody has the dongle open or the server watches it."""
        async def link(current):
            account = await data.account(self.db, current.account_id)
            return {"account": account["username"]}

        await self._publish(row, "link", link)
        if row.ref in self._kept or (self.hub and self.hub.watched(row.ref)):
            await self.watch(row)

    async def watch(self, row):
        await self._publish(row, "watch", {"watch": WATCH_SECONDS})

    async def keep_watched(self, row):
        """The server's own watch of a dongle, until unkeep(). One down/watch leaves now; repeat_watch renews it, one
        for each dongle however many pages have it open too. A send that fails is made up by the next renewal."""
        if row.ref in self._kept:
            return
        self._kept[row.ref] = row.account_id
        try:
            await self.watch(row)
        except (BrokerError, *Unavailable) as error:
            log.warning("watch not sent: %s", error.__class__.__name__)

    def unkeep(self, ref):
        """The server needs the watch no more: it expires on the dongle unless a page holds it."""
        self._kept.pop(ref, None)

    async def opened(self, row):
        """Somebody opens a dongle: ask it for its documents if they are not all here."""
        if self.online(row) and self.caps(row) is None:
            await self._publish(row, "hello", {})
        await self.watch(row)

    async def hello_all(self):
        """After the start or a lost broker: every dongle sends its documents again, at most 10 a second."""
        wait = self.retry_wait
        while True:
            try:
                await self.db.connect()
                for row in await self.devices.all_linked():
                    if row.login not in self._probed:
                        self._ask[row.login] = row
                break
            except Unavailable as error:
                log.warning("the dongles could not be listed (%s), trying again", error.__class__.__name__)
                await asyncio.sleep(wait)
                wait = min(wait * 2, RETRY_MAX)
        await self._ask_queued()

    async def _ask_queued(self):
        """down/hello to each queued dongle. One that fails goes to the back and is tried again after a wait; a dongle
        counts as asked only once its question has left."""
        wait = self.retry_wait
        while self._ask:
            login, row = next(iter(self._ask.items()))
            try:
                if row is None:
                    row = await self.devices.row_by_login(login)
                sent = bool(row) and row.state == "linked" and await self._publish(row, "hello", {})
            except (BrokerError, *Unavailable) as error:
                log.warning("a dongle could not be asked for its state (%s), trying again", error.__class__.__name__)
                if login in self._ask:
                    self._ask.move_to_end(login)
                await asyncio.sleep(wait)
                wait = min(wait * 2, RETRY_MAX)
                continue
            wait = self.retry_wait
            self._ask.pop(login, None)
            if sent:
                self._probed.add(login)
                await asyncio.sleep(self.hello_interval)

    async def repeat_watch(self):
        """Every 30 s while a page, an app or the server watches a dongle (down/watch expires)."""
        while True:
            await asyncio.sleep(WATCH_REPEAT)
            await self.watch_once()

    async def watch_once(self):
        wanted = set(self.hub.watches()) if self.hub else set()
        wanted.update((account_id, ref) for ref, account_id in self._kept.items())
        for account_id, ref in wanted:
            try:
                row = await data.dongle(self.db, account_id, ref)
                if row:
                    await self.watch(row)
            except (BrokerError, *Unavailable) as error:
                log.warning("watch not repeated: %s", error.__class__.__name__)
