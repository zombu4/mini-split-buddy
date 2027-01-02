# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The broker configuration against a real mosquitto, started in a temporary folder.

MSB_TEST_MOSQUITTO_PREFIX names the installation (default /opt/homebrew/opt/mosquitto). The same file is run again on
the installed server, where the prefix is /usr.
"""
import asyncio
import glob
import json
import os
import secrets
import shutil
import socket
import subprocess
import tempfile
import time
import unittest
from unittest import mock

import tests  # noqa: F401
from tests import dbfixture
from msbsetup import mosquitto
from msbweb import broker, config, data, devices, messages

PREFIX = os.environ.get("MSB_TEST_MOSQUITTO_PREFIX", "/opt/homebrew/opt/mosquitto")


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def program(name):
    for folder in ("sbin", "bin"):
        path = os.path.join(PREFIX, folder, name)
        if os.path.exists(path):
            return path
    return shutil.which(name)


def plugin():
    for pattern in ("lib/mosquitto_dynamic_security.so", "lib/*/mosquitto_dynamic_security.so"):
        found = glob.glob(os.path.join(PREFIX, pattern))
        if found:
            return found[0]
    raise unittest.SkipTest("no dynamic security plugin under " + PREFIX)


class Live(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.folder = tempfile.TemporaryDirectory()
        root = self.folder.name
        self.paths = mosquitto.Paths(plugin=plugin(), dynsec=f"{root}/dynsec.json", cert=f"{root}/dongle.crt",
                                     key=f"{root}/dongle.key", dongle_port=free_port(), local_port=free_port())
        subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1",
                        "-nodes", "-days", "2", "-subj", "/", "-addext", "subjectAltName=critical,IP:127.0.0.1",
                        "-keyout", self.paths.key, "-out", self.paths.cert], check=True, capture_output=True)
        self.password = secrets.token_hex(16)

        def ctrl(argv, **kwargs):
            return subprocess.run([program("mosquitto_ctrl"), *argv[1:]], **kwargs)

        mosquitto.init_dynsec(self.paths.dynsec, self.password, run=ctrl)
        with open(f"{root}/mosquitto.conf", "w", encoding="utf-8") as out:
            out.write(mosquitto.render_conf(self.paths))
        self.server = subprocess.Popen([program("mosquitto"), "-c", f"{root}/mosquitto.conf"],
                                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        settings = config.Settings("x", self.password, "web.example.org", "line", "web",
                                   broker_port=self.paths.local_port, broker_ca=self.paths.cert)
        self.broker = broker.Broker(settings)
        self.seen = []
        self.broker.on_message(lambda topic, payload, retain, stamp: self.seen.append((topic, payload)))
        await self.broker.start()
        await asyncio.wait_for(self.broker.connected.wait(), 20)
        self.probes = []
        self.a, self.b = secrets.token_hex(16), secrets.token_hex(16)
        self.key_a, self.key_b = secrets.token_hex(32), secrets.token_hex(32)
        await self.broker.add_dongle(self.a, self.key_a)
        await self.broker.add_dongle(self.b, self.key_b)

    async def asyncTearDown(self):
        for probe in self.probes:
            probe.close()
        await self.broker.stop()
        self.server.terminate()
        self.server.wait(10)
        self.folder.cleanup()

    def probe(self, login, password, client_id=None, will=None):
        import paho.mqtt.client as mqtt
        made = mosquitto._Probe("127.0.0.1", self.paths.dongle_port, self.paths.cert, login, password, will)
        if client_id is not None:
            made.close()
            made.client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=client_id)
            made.client.tls_set_context(mosquitto.tls_context(self.paths.cert))
            made.client.username_pw_set(login, password)
            made.client.on_message = lambda c, u, m: made.messages.append((m.topic, m.payload))
            made.client.connect("127.0.0.1", self.paths.dongle_port)
            made.client.loop_start()
            time.sleep(1)
        self.probes.append(made)
        return made

    async def settle(self):
        await asyncio.sleep(1)

    async def test_no_login_and_unknown_user_refused(self):
        self.assertFalse(self.probe(None, None).connected)
        self.assertFalse(self.probe("nobody", "x").connected)
        self.assertEqual(await self.check(), [])

    async def test_one_dongle_reaches_nothing_of_another(self):
        a = self.probe(self.a, self.key_a)
        self.assertTrue(a.connected)
        a.subscribe(f"msb/d/{self.b}/down/#")
        a.subscribe(f"msb/d/{self.a}/down/#")
        a.publish(f"msb/d/{self.b}/up/state", b"{}")
        a.publish(f"msb/d/{self.a}/down/cmd", b"{}")
        await self.settle()
        self.broker.publish(f"msb/d/{self.b}/down/hello", b"{}")
        await self.settle()
        self.assertEqual(a.messages, [])
        self.assertNotIn(f"msb/d/{self.b}/up/state", [t for t, _ in self.seen])

    async def test_client_id_cannot_take_over(self):
        a = self.probe(self.a, self.key_a)
        a.subscribe(f"msb/d/{self.a}/down/#")
        self.probe(self.b, self.key_b, client_id=self.a)
        self.probe(self.b, self.key_b, client_id=broker.WEB_USER)
        await self.settle()
        self.assertTrue(self.broker.connected.is_set())
        self.broker.publish(f"msb/d/{self.a}/down/hello", b"{}")
        await self.settle()
        self.assertEqual(a.messages, [(f"msb/d/{self.a}/down/hello", b"{}")])

    def web_probe(self, port, client_id):
        made = mosquitto._Probe("127.0.0.1", port, self.paths.cert, broker.WEB_USER, self.password,
                                client_id=client_id)
        self.probes.append(made)
        return made.connected

    async def test_the_web_login_passes_only_with_its_id_on_its_own_listener(self):
        self.assertFalse(self.web_probe(self.paths.dongle_port, broker.APP_CLIENT_ID))
        self.assertFalse(self.web_probe(self.paths.local_port, "another-id"))
        self.assertTrue(self.broker.connected.is_set())

    async def test_the_binding_survives_new_logins_and_a_restart(self):
        await self.broker.add_dongle(secrets.token_hex(16), secrets.token_hex(32))   # the plugin writes its file
        self.server.terminate()
        self.server.wait(10)
        with open(self.paths.dynsec, encoding="utf-8") as handle:
            clients = json.load(handle)["clients"]
        self.assertEqual([c.get("clientid") for c in clients if c["username"] == broker.WEB_USER],
                         [broker.APP_CLIENT_ID])
        self.server = subprocess.Popen([program("mosquitto"), "-c", f"{self.folder.name}/mosquitto.conf"],
                                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        await asyncio.sleep(1)
        self.assertFalse(self.web_probe(self.paths.local_port, "another-id"))

    async def test_a_retained_online_flag_is_replayed_until_it_is_cleared(self):
        flag = f"msb/d/{self.a}/up/online"
        a = self.probe(self.a, self.key_a, will=flag)
        self.assertTrue(a.connected)
        a.publish(flag, b"1", retain=True)
        await self.settle()
        self.assertIn((flag, b"1"), self.seen)

        async def replayed():
            kept = []
            await self.broker.stop()
            self.broker = broker.Broker(self.broker.settings)
            self.broker.on_message(lambda topic, payload, retain, stamp: kept.append((topic, payload, retain)))
            await self.broker.start()
            await asyncio.wait_for(self.broker.connected.wait(), 20)
            await self.settle()
            return [(payload, retain) for topic, payload, retain in kept if topic == flag]

        self.assertEqual(await replayed(), [(b"1", True)])
        await self.broker.clear_online(self.a)
        self.assertEqual(await replayed(), [])

    async def check(self):
        """As the installer runs it: with the web app stopped, whose client id the check takes."""
        await self.broker.stop()
        failed = await asyncio.to_thread(mosquitto.check_refusals, "127.0.0.1", self.paths.dongle_port,
                                         self.paths.cert, self.password, self.paths.local_port)
        await self.restart_app()
        return failed

    async def restart_app(self, *callbacks):
        self.broker = broker.Broker(self.broker.settings)
        for callback in callbacks:
            self.broker.on_message(callback)
        await self.broker.start()
        await asyncio.wait_for(self.broker.connected.wait(), 20)

    async def test_the_check_watches_with_a_login_of_its_own(self):
        """Review 71, Minor 2: what is looked for is looked for by a disposable observer."""
        made, real = [], mosquitto._Probe.subscribe

        def noted(probe, *topics):
            made.append((probe.client._client_id.decode(), topics))
            return real(probe, *topics)

        with mock.patch.object(mosquitto._Probe, "subscribe", noted):
            self.assertEqual(await self.check(), [])
        watching = [name for name, topics in made if any(t.endswith("/up/online") for t in topics)]
        self.assertTrue(watching)
        self.assertNotIn(broker.APP_CLIENT_ID, watching)
        self.assertEqual([c for c in await self.broker.list_clients() if c.startswith("msb-check-")], [])

    async def test_an_observer_that_cannot_subscribe_fails_the_check(self):
        real = mosquitto._Probe.subscribe

        def refused(probe, *topics):
            if probe.client._client_id.startswith(b"msb-check-"):
                return False
            return real(probe, *topics)

        with mock.patch.object(mosquitto._Probe, "subscribe", refused):
            self.assertIn("the check's observer could not subscribe and receive", await self.check())

    async def test_a_clear_without_an_acknowledgment_fails_the_check(self):
        with mock.patch.object(mosquitto._Probe, "publish_acknowledged", lambda *args, **more: False):
            self.assertIn("a clear of a retained message was not acknowledged", await self.check())

    async def test_a_web_app_that_takes_a_replayed_state_fails_the_check(self):
        """Review 71, #58 point 2: the replay goes through the web app's own intake."""
        def takes(store, topic, payload, retain=False, stamp=None):
            store._queues[0].put_nowait(topic)

        with mock.patch.object(messages.Store, "receive", takes):
            self.assertEqual(await self.check(), ["the web app takes a replayed state"])

    async def test_a_state_that_is_not_replayed_fails_the_check(self):
        """Review 85, Important 3."""
        real = mosquitto._Probe.publish

        def lost(probe, topic, payload, retain=False):
            if not (retain and topic.endswith("/up/state")):
                real(probe, topic, payload, retain)

        with mock.patch.object(mosquitto._Probe, "publish", lost):
            self.assertEqual(await self.check(), ["a retained state of the dongle is not replayed"])

    async def test_a_web_login_that_is_not_handed_the_state_fails_the_check(self):
        """Final check 100, Minor 1: a site's own rule in the web app's role."""
        await self.broker._request("addRoleACL", rolename="web", acltype="publishClientReceive",
                                   topic="msb/d/+/up/state", priority=10, allow=False)
        self.assertEqual(await self.check(), ["the dongle's state does not reach the web app"])

    async def test_a_state_that_stays_after_its_clear_fails_the_check(self):
        """Final check 100, Minor 2: the clear is acknowledged and the broker keeps the state."""
        real = mosquitto._Probe.publish_acknowledged

        def kept(probe, topic, *args, **more):
            return True if topic.endswith("/up/state") else real(probe, topic, *args, **more)

        with mock.patch.object(mosquitto._Probe, "publish_acknowledged", kept):
            self.assertEqual(await self.check(), ["a cleared state is still replayed"])

    async def test_a_web_app_that_cannot_subscribe_fails_the_check(self):
        real = mosquitto._Probe.subscribe

        def refused(probe, *topics):
            return False if "msb/#" in topics else real(probe, *topics)

        with mock.patch.object(mosquitto._Probe, "subscribe", refused):
            self.assertEqual(await self.check(), ["the web app's subscription was refused"])

    async def test_silence_alone_is_no_refusal(self):
        real = mosquitto._Probe.wait_for

        def deaf(probe, topic, seconds=5):
            if probe.client._client_id.startswith(b"msb-check-"):
                return real(probe, topic, seconds)
            return False

        with mock.patch.object(mosquitto._Probe, "wait_for", deaf):
            failed = await self.check()
        self.assertIn("the check's dongle does not receive its own topics", failed)
        self.assertIn("what the check's dongle publishes does not reach the web app", failed)

    async def test_temporary_logins_that_stay_fail_the_check(self):
        """Review 85, Minor 3: the removal is lost, and nothing answers for it."""
        real = mosquitto._Probe.publish

        def lost(probe, topic, payload, retain=False):
            if not (topic == mosquitto.CONTROL and "deleteClient" in payload):
                real(probe, topic, payload, retain)

        with mock.patch.object(mosquitto._Probe, "publish", lost):
            failed = await self.check()
        self.assertEqual(len(failed), 1, failed)
        self.assertIn("still there: client ", failed[0])
        self.assertIn("client msb-check-", failed[0])

    async def test_a_passing_check_leaves_no_login_or_role(self):
        before = (sorted(await self.broker.list_clients()), sorted(await self.broker.list_roles()))
        self.assertEqual(await self.check(), [])
        self.assertEqual((sorted(await self.broker.list_clients()), sorted(await self.broker.list_roles())), before)

    async def test_a_replayed_state_changes_nothing_across_a_resubscription(self):
        """Review 71, #58 point 2, through the application: neither the state nor the time it was last seen."""
        fixture = await dbfixture.Fixture().start()
        self.addAsyncCleanup(fixture.stop)
        account = await fixture.account("alice")
        login, ref = await fixture.dongle(account, login=self.a)
        a = self.probe(self.a, self.key_a)
        for kind, payload in (("state", b'{"valid":true,"link":true}'), ("caps", b'{"protocol":"AUX"}'),
                              ("hello", b'{"fw":"x","proto":1}'), ("unlink", b"{}")):
            a.publish(f"msb/d/{self.a}/up/{kind}", payload, retain=True)
        await self.settle()
        a.close()
        self.probes.remove(a)
        await self.broker.stop()
        self.broker = broker.Broker(self.broker.settings)
        app = devices.Devices(fixture.db, self.broker)
        store = messages.Store(fixture.db, self.broker, app)
        kept = []
        self.broker.on_message(lambda topic, payload, retain, stamp: kept.append((topic, retain)))
        store.start()
        self.addAsyncCleanup(store.stop)
        store.connected = lambda: None                      # no hello sweep: only what is replayed arrives
        await self.broker.start()
        await asyncio.wait_for(self.broker.connected.wait(), 20)
        await self.settle()
        await store.drain()
        self.assertIn((f"msb/d/{self.a}/up/state", True), kept)
        row = await data.dongle_any_state(fixture.db, account, ref)
        self.assertEqual((row.state, row.last_seen, store.state(row), store.caps(row), store.online(row)),
                         ("linked", None, None, None, False))

    async def test_a_retired_login_leaves_no_retained_flag(self):
        """Review 71, Minor 1: the client is switched off, the flag cleared, and the client removed last."""
        flag = f"msb/d/{self.a}/up/online"
        a = self.probe(self.a, self.key_a, will=flag)
        a.publish(flag, b"1", retain=True)
        await self.settle()
        await devices.Devices(None, self.broker)._retire(self.a)
        await self.settle()
        self.assertNotIn(self.a, await self.broker.list_clients())
        kept = []
        await self.broker.stop()
        await self.restart_app(lambda topic, payload, retain, stamp: kept.append(topic))
        await self.settle()
        self.assertNotIn(flag, kept)

    async def test_delete_waits_until_the_client_is_gone(self):
        a = self.probe(self.a, self.key_a)
        await self.broker.delete_dongle(self.a)
        self.assertNotIn(self.a, await self.broker.list_clients())
        self.assertNotIn(broker.role_name(self.a), await self.broker.list_roles())
        self.seen.clear()
        a.publish(f"msb/d/{self.a}/up/state", b"{}")
        await self.settle()
        self.assertEqual(self.seen, [])

    async def test_new_password_for_a_client_that_is_there(self):
        a = self.probe(self.a, self.key_a)
        self.assertTrue(a.connected)
        new = secrets.token_hex(32)
        self.assertTrue(await self.broker.set_password(self.a, new))
        await self.settle()
        self.assertFalse(self.probe(self.a, self.key_a).connected)
        again = self.probe(self.a, new)
        self.assertTrue(again.connected)
        again.subscribe(f"msb/d/{self.a}/down/#")   # the role stays
        await self.settle()
        self.broker.publish(f"msb/d/{self.a}/down/hello", b"{}")
        await self.settle()
        self.assertEqual(again.messages, [(f"msb/d/{self.a}/down/hello", b"{}")])
        self.assertFalse(await self.broker.set_password(secrets.token_hex(16), new))

    async def test_too_large_message_not_delivered(self):
        a = self.probe(self.a, self.key_a)
        a.publish(f"msb/d/{self.a}/up/state", b"x" * 8193)
        await self.settle()
        self.assertEqual(self.seen, [])

    async def test_dynsec_file_denies_by_default(self):
        with open(self.paths.dynsec, encoding="utf-8") as handle:
            content = json.load(handle)
        self.assertEqual(set(content["defaultACLAccess"].values()), {False})
        self.assertNotIn("anonymousGroup", content)


if __name__ == "__main__":
    unittest.main()
