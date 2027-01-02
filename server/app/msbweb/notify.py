# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""A person's notices: on the website, by Web Push and by mail (the automations design, section 8).

Not msbweb/notices.py, which holds the administrator's warnings of the machine. Sending runs in the background; a
failure is logged without the address or the text.
"""
import asyncio
import logging
import smtplib
import time

from msbweb import data, limits, security

log = logging.getLogger("msbweb.notify")

SUBJECT = "Mini Split Buddy"
AT_ONCE = 10       # push and mail sends in flight
RETRY_FIRST = 30   # seconds before a stored notice that could not be sent is tried again; doubles up to RETRY_MOST
RETRY_MOST = 3600


def _passing(error):
    """Whether a mail that failed this way may be taken later: a 4xx answer or the network."""
    if isinstance(error, smtplib.SMTPRecipientsRefused):
        return all(400 <= code < 500 for code, _ in error.recipients.values())
    if isinstance(error, (smtplib.SMTPConnectError, smtplib.SMTPServerDisconnected)):
        return True
    if isinstance(error, smtplib.SMTPResponseException):
        return 400 <= error.smtp_code < 500
    return not isinstance(error, smtplib.SMTPException)       # SMTPException is an OSError too


class Notifier:
    def __init__(self, db, hub, mailer, push, spawn, clock=time.time, monotonic=time.monotonic):
        self.db, self.hub, self.mailer, self.push = db, hub, mailer, push
        self.spawn, self.clock, self.monotonic = spawn, clock, monotonic
        self._pool = asyncio.Semaphore(AT_ONCE)
        self.hour = limits.new("notices_hour")
        self.mail_day = limits.new("notice_mail_day")
        self._busy = set()        # numbers of the stored notices being delivered
        self._counted = set()     # of them, those counted against the hour already
        self._mail_counted = set()    # and those counted against the day's mails
        self._retry = {}          # number -> (failures, the monotonic time it is next tried)

    def entry(self, note):
        """Delivers a stored notice (notice_outbox) in the background, one delivery of an entry at a time and none
        before the wait after a failure is over."""
        number = note["id"]
        if number not in self._busy and self.monotonic() >= self._retry.get(number, (0, 0))[1]:
            self._busy.add(number)
            self.spawn(self._entry(number))

    async def _entry(self, number):
        """What is done (a channel, a browser that was pushed to) is recorded with the entry, so that a failure or a
        stop leaves only the rest to be delivered. The website's notice and its recording are one transaction. The
        channels are read anew each time: one switched off meanwhile is not delivered."""
        try:
            note = await data.outbox_entry(self.db, number)       # read now: it may be delivered and gone
            if not note:
                return
            account = await data.time_settings(self.db, note["account_id"])
            if account and not account["disabled"] and not account["deleting"] \
                    and (number in self._counted or self.hour.allow(note["account_id"], self.monotonic())):
                self._counted.add(number)
                if note["channels"] is None:
                    channels = [c for c in ("web", "push", "mail") if account["notify_" + c]]
                else:
                    channels = [c for c in note["channels"].split(",") if c]
                title, text = await self._words(note["account_id"], note["ref"], note["text"])
                done = {d for d in note["done"].split(",") if d}
                failed = False
                for channel in channels:
                    if channel in done:
                        continue
                    if channel == "web":
                        async with self.db.transaction() as tx:
                            made = await self._notice(tx, note["account_id"], note["ref"], title, text)
                            done.add(channel)
                            await data.set_outbox_done(tx, number, done)
                        await self.hub.push_account(note["account_id"], "notice", {"id": made})
                    else:
                        if await self._out(channel, note["account_id"], title, text, done, number):
                            done.add(channel)
                        else:
                            failed = True
                        await data.set_outbox_done(self.db, number, done)
                if failed:
                    failures = self._retry.get(number, (0, 0))[0] + 1
                    wait = min(RETRY_FIRST * 2 ** min(failures - 1, 10), RETRY_MOST)
                    self._retry[number] = (failures, self.monotonic() + wait)
                    return
            await data.delete_outbox(self.db, number)
            self._counted.discard(number)
            self._mail_counted.discard(number)
            self._retry.pop(number, None)
        finally:
            self._busy.discard(number)

    async def reconcile(self):
        """Forgets what is held about stored notices that are gone without having been delivered (purged by age, or
        removed with their account or dongle). One being delivered is left to its delivery. Only what was held before
        the entries are read is judged: a notice stored meanwhile is not among them."""
        known = set(self._retry) | self._counted | self._mail_counted
        if not known:
            return
        gone = known - {note["id"] for note in await data.outbox(self.db)} - self._busy
        self._counted -= gone
        self._mail_counted -= gone
        for number in gone:
            self._retry.pop(number, None)

    async def _words(self, account_id, ref, text):
        """(title, text) of a notice: the title is the dongle's name, else the service's."""
        row = await data.dongle(self.db, account_id, ref) if ref else None
        return (row.name if row and row.name else SUBJECT), text[:200]

    async def _notice(self, db, account_id, ref, title, text):
        full = text if title == SUBJECT else f"{title}: {text}"[:200]
        return await data.add_notice(db, account_id, ref, full, int(self.clock()))

    async def _out(self, channel, account_id, title, text, done, number):
        """By push or by mail. False where a later attempt may still reach a destination; True where there is
        nothing left to try: taken, refused for good, gone, switched off or nobody to send to."""
        if channel == "push":
            return not (await self._push(account_id, {"title": title, "body": text}, done))[1]
        return await self._mail(account_id, title, text, number)

    async def _mail(self, account_id, title, text, number):
        if not self.mailer.available:
            return True
        async with self._pool:
            # Read with the slot held: the address and the account as they are when the mail leaves.
            account = await data.time_settings(self.db, account_id)
            if not account or account["disabled"] or account["deleting"] or not account["email_confirmed"]:
                return True
            if number not in self._mail_counted:
                if not self.mail_day.allow(account_id, self.monotonic()):
                    return True
                self._mail_counted.add(number)        # one mail of the day, however often it is tried
            try:
                await self.mailer.send(account["email"], SUBJECT, f"{title}: {text}\n")
            except (OSError, smtplib.SMTPException) as error:
                log.warning("notice mail not sent: %s", error.__class__.__name__)
                return not _passing(error)
        return True

    async def _push(self, account_id, message, done=None):
        """To every subscription whose session or app token is still good, but those already done. Returns (how many
        were taken, whether one is to be tried again); done gets the numbers of those that need nothing more."""
        done = set() if done is None else done

        async def one(number):
            async with self._pool:
                # Read with the slot held: a device removed, moved or signed out while it waited is not sent to.
                subscription = await data.push_subscription(self.db, account_id, number)
                if not subscription:
                    return None
                credential = subscription["credential_hash"]
                if not (await security.credential_alive(self.db, "session", credential)
                        or await security.credential_alive(self.db, "token", credential)):
                    return None       # run out: kept for the next visit, which gives it the new sign-in
                outcome = await self.push.send(subscription["endpoint"], subscription["p256dh"],
                                               subscription["auth"], message)
            if outcome == "gone":
                await data.delete_push(self.db, account_id, number)
            if outcome != "retry":
                done.add(str(number))
            return outcome

        numbers = [s["id"] for s in await data.push_subscriptions(self.db, account_id)]
        done.difference_update({d for d in done if d.isdigit()} - {str(n) for n in numbers})
        outcomes = await asyncio.gather(*(one(n) for n in numbers if str(n) not in done))
        return outcomes.count("sent"), "retry" in outcomes

    async def test(self, account_id):
        """"Send a test": to every subscription, whatever the switches say. Returns how many were taken."""
        return (await self._push(account_id, {"title": SUBJECT, "body": "This is a test notice."}))[0]
