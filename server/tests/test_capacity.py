# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The maintenance traffic at the limit of dongles a server takes: a broker that drops several times, the reconcile and
the hello sweep that follow, every dongle's reply at once, and browsers that have stopped reading.

What is asserted are counts. The durations of the run are printed."""
import asyncio
import json
import secrets
import time

from tests.apphelper import AppCase
from msbweb import limits


class Stuck:
    async def send_json(self, value):
        await asyncio.Event().wait()

    async def close(self):
        pass


class Reading:
    def __init__(self):
        self.count = 0

    async def send_json(self, value):
        self.count += 1

    async def close(self):
        pass


class Capacity(AppCase):
    async def test_a_flapping_broker_with_every_dongle_the_server_takes(self):
        count = limits.number("dongles_per_server")
        user = await self.sign_in("alice")
        logins = [secrets.token_hex(16) for _ in range(count)]
        async with self.db.transaction() as tx:
            for login in logins:
                await tx.execute("INSERT INTO devices (id, ref, account_id, state, created) "
                                 "VALUES (UNHEX(%s), %s, %s, 'linked', 0)", (login, login[:16], user.id))
        for login in logins:
            self.broker.clients[login] = {"password": "x", "enabled": True}
            self.broker.roles.add("d-" + login)
        services, store = self.services, self.services.store
        while not services.ready:
            await asyncio.sleep(0.01)
        half = limits.number("sockets_per_account") // 2
        readers = [Reading() for _ in range(half)] + [Stuck() for _ in range(half)]
        for number, reader in enumerate(readers):
            await services.hub.attach(reader, user.id)
            for login in logins[number::200]:
                await services.hub.watch(reader, login[:16])

        self.broker.published.clear()
        self.broker.calls.clear()
        began = time.monotonic()
        for _ in range(5):
            self.broker.go_down()
            self.broker.come_up()
            await asyncio.sleep(0)
        await services.settle()
        await store._sweep
        recovered = time.monotonic() - began
        hellos = [t for t, _ in self.broker.published if t.endswith("/down/hello")]
        self.assertEqual((len(hellos), len(set(hellos))), (count, count))
        self.assertLessEqual(len([c for c in self.broker.calls if c[0] == "listRoles"]), 2)     # never side by side

        began = time.monotonic()
        for login in logins:
            for kind, value in (("online", b"1"), ("hello", b'{"fw":"x","proto":1}'), ("caps", b'{"protocol":"AUX"}'),
                                ("state", b'{"valid":true,"link":true}')):
                self.broker.deliver(f"msb/d/{login}/up/{kind}", value)
        queued = store.queued()
        pending = asyncio.get_running_loop().create_future()
        services.commands._pending["last"] = type("P", (), {"login": logins[0], "future": pending})()
        self.broker.deliver(f"msb/d/{logins[0]}/up/result", b'{"ref":"last","status":200}')
        self.assertTrue(pending.done())          # ahead of every report that waits
        services.commands._pending.clear()
        await store.drain()
        intake = time.monotonic() - began
        self.assertEqual((queued, store.dropped), (4 * count, 0))
        began = time.monotonic()
        await store.watch_once()
        watched = time.monotonic() - began
        print(f"\n{count} dongles: recovery without the pacing {recovered:.1f} s (paced sweep adds {count / 10:.0f} s), "
              f"{queued} replies handled in {intake:.1f} s (so the last of them waited that long), "
              f"watch repeat of {len(services.hub.watches())} watches {watched:.2f} s")
