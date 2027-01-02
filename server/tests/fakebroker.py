# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""A broker in memory with the calls of msbweb.broker.Broker, recording what was asked of it."""
import asyncio
import itertools

from msbweb.broker import BrokerError, role_name


class FakeBroker:
    def __init__(self, connected=True):
        self.clients = {}        # login -> {"password", "enabled"}
        self.roles = set()
        self.calls = []          # (call, login or topic)
        self.published = []      # (topic, payload)
        self.cleared = []        # logins whose retained online flag was cleared
        self.delay = 0.0         # seconds each login call takes
        self.failing = False
        self.failing_calls = set()  # names of the calls that fail while the broker stays connected
        self.connected = None
        self._start_connected = connected
        self._messages, self._connects, self._disconnects = [], [], []
        self._credentials = []
        self._order = itertools.count(1)

    async def start(self):
        self.connected = asyncio.Event()
        if self._start_connected:
            self.come_up()

    async def stop(self):
        pass

    def come_up(self):
        self.connected.set()
        for callback in self._connects:
            callback()

    def go_down(self):
        self.connected.clear()
        for callback in self._disconnects:
            callback()

    def on_disconnected(self, callback):
        self._disconnects.append(callback)

    def on_message(self, callback):
        self._messages.append(callback)

    def on_connected(self, callback):
        self._connects.append(callback)

    def stamp(self):
        return next(self._order)

    def on_credentials(self, callback):
        self._credentials.append(callback)

    def _credentials_changed(self, login):
        for callback in self._credentials:
            callback(login)

    def deliver(self, topic, payload, retain=False, stamp=None):
        """stamp: taken with stamp() at an earlier time, for a message received then and handled only now."""
        stamp = self.stamp() if stamp is None else stamp
        for callback in self._messages:
            callback(topic, payload, retain, stamp)

    async def _call(self, name, login):
        self.calls.append((name, login))
        await asyncio.sleep(self.delay)
        if self.failing or name in self.failing_calls or not self.connected.is_set():
            raise BrokerError(name)

    def publish(self, topic, payload):
        if self.failing or not self.connected.is_set():
            raise BrokerError("publish")
        self.published.append((topic, payload))

    async def clear_online(self, login):
        await self._call("clear", login)
        self.cleared.append(login)

    async def add_dongle(self, login, password):
        await self._call("add", login)
        self.clients[login] = {"password": password, "enabled": True}
        self.roles.add(role_name(login))

    async def set_password(self, login, password):
        await self._call("password", login)
        if login not in self.clients:
            return False
        self.clients[login]["password"] = password
        self._credentials_changed(login)
        return True

    async def delete_dongle(self, login):
        await self._call("delete", login)
        self.clients.pop(login, None)
        self.roles.discard(role_name(login))
        self._credentials_changed(login)

    async def enable(self, login):
        await self._call("enable", login)
        self.clients[login]["enabled"] = True

    async def disable(self, login, ignore_missing=False):
        await self._call("disable", login)
        if login in self.clients or not ignore_missing:
            self.clients[login]["enabled"] = False

    async def list_clients(self):
        await self._call("listClients", "")
        return ["msbweb", *self.clients]

    async def list_roles(self):
        await self._call("listRoles", "")
        return ["web", *self.roles]
