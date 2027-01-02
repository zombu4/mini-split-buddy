# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Regression tests for the findings of the 121st review of the server."""
import asyncio
import smtplib
import unittest
from unittest import mock

from tests import test_indoor_fan as indoor
from tests.autohelper import AutoCase
from tests.test_notify import AUTH, ENDPOINT, UA_PUBLIC
from msbweb import data

OTHER = ENDPOINT + "other"
LOG = "msbweb.automations"


class Mail:
    """A mail server that fails as told, then takes."""
    available = True

    def __init__(self, *failures):
        self.failures, self.tries, self.sent = list(failures), 0, []

    async def send(self, to, subject, text):
        self.tries += 1
        if self.failures:
            raise self.failures.pop(0)
        self.sent.append(to)


class Slot(asyncio.Semaphore):
    """The one send slot, taken; asked says that a send waits for it."""

    def __init__(self):
        super().__init__(0)
        self.asked = asyncio.Event()

    async def acquire(self):
        self.asked.set()
        return await super().acquire()


class Delivery(AutoCase):
    async def asyncSetUp(self):
        await super().asyncSetUp()
        self.notifier = self.engine.notify = self.services.notifier
        self.notifier.monotonic = self.clock
        self.posts, self.statuses = [], {}      # address -> what it answers, in order; then 201

        async def post(url, body, headers):
            self.posts.append(str(url))
            status = self.statuses.get(str(url), [])
            status = status.pop(0) if status else 201
            if isinstance(status, Exception):
                raise status
            return status

        self.services.webpush.post = post
        _, self.ref = await self.dongle(self.user)

    async def subscribe(self, endpoint=ENDPOINT):
        response = await self.user.call("POST", "/api/v1/push/subscriptions",
                                        {"endpoint": endpoint, "p256dh": UA_PUBLIC, "auth": AUTH, "enroll": True})
        self.assertEqual(response.status, 200)
        return (await response.json())["id"]

    async def confirmed(self, mail):
        self.notifier.mailer = mail
        await self.db.execute("UPDATE accounts SET email_confirmed = 1 WHERE id = %s", (self.user.id,))

    async def store_notice(self, channels, event="e"):
        await data.add_outbox(self.db, self.user.id, self.ref, event, "hello", channels, int(self.clock()))

    async def sweep(self, later=0):
        """The engine's look at the stored notices, later seconds from now."""
        self.clock.now += later
        await self.engine._send_outbox()
        await self.services.settle()

    async def pending(self):
        return len(await data.outbox(self.db))

    async def website(self):
        return len(await self.db.fetch("SELECT id FROM user_notices WHERE account_id = %s", (self.user.id,)))

    async def test_a_push_that_could_not_be_taken_is_tried_again_where_it_failed(self):
        await self.subscribe()
        await self.subscribe(OTHER)
        self.statuses[OTHER] = [503, asyncio.TimeoutError(), 429]
        await self.store_notice(["web", "push"])
        with self.assertLogs("msbweb.webpush", "WARNING"):
            await self.sweep()
            self.assertEqual((await self.pending(), await self.website(), sorted(self.posts)),
                             (1, 1, [ENDPOINT, OTHER]))
            for early, due in ((29, 1), (59, 1), (119, 1)):         # the wait doubles
                count = len(self.posts)
                await self.sweep(early)
                self.assertEqual(len(self.posts), count)
                await self.sweep(due)
                self.assertEqual(self.posts[count:], [OTHER])
        self.assertEqual((await self.pending(), await self.website()), (0, 1))

    async def test_a_push_refused_for_good_or_gone_is_not_tried_again(self):
        await self.subscribe()
        await self.subscribe(OTHER)
        self.statuses = {ENDPOINT: [403], OTHER: [410]}
        await self.store_notice(["push"])
        with self.assertLogs("msbweb.webpush", "WARNING"):
            await self.sweep()
        self.assertEqual(await self.pending(), 0)

    async def test_a_channel_switched_off_meanwhile_is_not_tried_again(self):
        await self.subscribe()
        await self.patch_account(notify_push=True)
        self.statuses[ENDPOINT] = [503]
        await self.store_notice(None)
        with self.assertLogs("msbweb.webpush", "WARNING"):
            await self.sweep()
        await self.patch_account(notify_push=False)
        await self.sweep(30)
        self.assertEqual((len(self.posts), await self.pending(), await self.website()), (1, 0, 1))

    async def test_a_mail_that_could_not_be_taken_is_tried_again_and_counted_once(self):
        mail = Mail(smtplib.SMTPResponseException(451, b"later"), ConnectionRefusedError(),
                    smtplib.SMTPRecipientsRefused({"a@b.c": (450, b"busy")}))
        await self.confirmed(mail)
        counted = []
        allow = self.notifier.mail_day.allow
        with mock.patch.object(self.notifier.mail_day, "allow",
                               lambda *a: counted.append(a) or allow(*a)), \
                self.assertLogs("msbweb.notify", "WARNING"):
            await self.store_notice(["web", "mail"])
            await self.sweep()
            for wait in (30, 60, 120):
                self.assertEqual(await self.pending(), 1)
                await self.sweep(wait)
        self.assertEqual((mail.tries, len(mail.sent), len(counted)), (4, 1, 1))
        self.assertEqual((await self.pending(), await self.website()), (0, 1))

    async def test_a_mail_refused_for_good_is_not_tried_again(self):
        await self.confirmed(Mail(smtplib.SMTPRecipientsRefused({"a@b.c": (550, b"no such box")})))
        await self.store_notice(["mail"])
        with self.assertLogs("msbweb.notify", "WARNING"):
            await self.sweep()
        self.assertEqual(await self.pending(), 0)

    async def while_the_slot_is_taken(self, send, change):
        """send() waits for a send slot; change() is done meanwhile; then the slot is given."""
        slot = self.notifier._pool = Slot()
        sending = asyncio.create_task(send())
        await asyncio.wait_for(slot.asked.wait(), 10)
        await change()
        slot.release()
        await sending

    async def test_a_device_removed_while_its_push_waits_is_not_sent_to(self):
        number = await self.subscribe()

        async def remove():
            await data.delete_push(self.db, self.user.id, number)

        await self.while_the_slot_is_taken(lambda: self.notifier.test(self.user.id), remove)
        self.assertEqual(self.posts, [])

    async def test_a_sign_in_that_runs_out_while_the_push_waits_is_not_sent_to(self):
        await self.subscribe()

        async def expire():
            await self.db.execute("UPDATE sessions SET last_used = 0 WHERE account_id = %s", (self.user.id,))

        await self.while_the_slot_is_taken(lambda: self.notifier.test(self.user.id), expire)
        self.assertEqual(self.posts, [])

    async def test_an_account_disabled_while_its_mail_waits_gets_none(self):
        mail = Mail()
        await self.confirmed(mail)

        async def disable():
            await self.db.execute("UPDATE accounts SET disabled = 1 WHERE id = %s", (self.user.id,))

        await self.store_notice(["mail"])

        async def send():
            await self.sweep()

        await self.while_the_slot_is_taken(send, disable)
        self.assertEqual(mail.tries, 0)


class QueuedReport(AutoCase):
    watches, running, fan_unit = indoor.Watching.watches, indoor.Watching.running, indoor.Watching.fan_unit
    row = indoor.Watching.row

    async def test_a_report_that_waited_for_a_worker_keeps_the_time_it_came(self):
        unit, _ = await self.running()
        release = asyncio.Event()
        real = self.services.devices.row_by_login

        async def held(login):
            await release.wait()
            return await real(login)

        with mock.patch.object(self.services.devices, "row_by_login", held), \
                self.assertLogs(LOG, "INFO") as logged:
            unit.send("state", unit.state)
            self.clock.now += 50
            unit.send("online", b"0")
            release.set()
            await self.services.store.drain()
        self.assertIn("indoor_fan disconnected, last sample 5 (50 s ago)", "\n".join(logged.output))


if __name__ == "__main__":
    unittest.main()
