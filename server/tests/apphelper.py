# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The whole web app on a test server: throwaway database, broker in memory, recording mailer."""
import os
import tempfile
import unittest

from aiohttp.test_utils import TestClient, TestServer

from tests import SERVER, dbfixture, fakebroker
from tests.test_mail import Recorder
from msbweb import api, app as appmod

WEB = "web.example.org"
ORIGIN = f"https://{WEB}"
PASSWORD = "correct horse battery"


class User:
    """A signed-in browser: the cookie and CSRF token are sent by hand (the cookie is for HTTPS only)."""

    def __init__(self, client, name, account_id, cookie, csrf):
        self.client, self.name, self.id, self.cookie, self.csrf = client, name, account_id, cookie, csrf

    def headers(self, change=False):
        headers = {"Cookie": f"{api.COOKIE}={self.cookie}"}
        if change:
            headers.update({"Origin": ORIGIN, "X-CSRF-Token": self.csrf, "Content-Type": "application/json"})
        return headers

    async def call(self, method, path, body=None, headers=None):
        change = method != "GET"
        return await self.client.request(
            method, path, json=({} if body is None and change else body),
            headers={**self.headers(change), **(headers or {})})


class AppCase(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.fx = await dbfixture.Fixture().start()
        self.db = self.fx.db
        self.folder = tempfile.TemporaryDirectory()
        settings = self.fx.settings
        settings.web_root = str(SERVER / "web")
        settings.notices = os.path.join(self.folder.name, "notices.json")
        settings.setup_check = os.path.join(self.folder.name, "setup-check")
        self.settings = settings
        self.broker = fakebroker.FakeBroker()
        self.mailer = Recorder(None)
        self.app = appmod.make_app(settings, self.db, self.broker, self.mailer)
        self.services = self.app[api.APP]
        self.services.devices.unlink_wait = 0
        self.services.store.hello_interval = 0
        self.prepare()
        self.client = TestClient(TestServer(self.app))
        await self.client.start_server()

    def prepare(self):
        """For a case that changes the services before the app starts."""

    async def asyncTearDown(self):
        await self.client.close()
        self.folder.cleanup()
        await self.fx.stop()

    async def sign_in(self, name, admin=False):
        account_id = await self.fx.account(name, PASSWORD, admin=admin)
        response = await self.client.post("/api/v1/session", json={"user": name, "password": PASSWORD},
                                          headers={"Origin": ORIGIN})
        document = await response.json()
        cookie = response.cookies[api.COOKIE].value
        self.client.session.cookie_jar.clear()
        return User(self.client, name, account_id, cookie, document["csrf"])

    async def dongle(self, user, name="unit"):
        """A linked dongle with its broker client; returns (login, ref)."""
        login, ref = await self.fx.dongle(user.id, name)
        await self.broker.add_dongle(login, "x")
        return login, ref
