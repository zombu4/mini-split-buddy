# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Mail, password reset and address confirmation (design 6.1).

Mail is optional. While none is set nothing is sent, no sender is made up, reset says it is not available and a new
address takes effect at once, unconfirmed. Links are built from the configured web name, never from a request.
"""
import asyncio
import email.message
import email.utils
import logging
import smtplib
import ssl
import time

from msbweb import data, db as dbmod, security

log = logging.getLogger("msbweb.mail")

RESET_LIFE = 3600
CONFIRM_LIFE = 7 * 86400
TIMEOUT = 30


class Unavailable(Exception):
    """No mail account is set."""


class Mailer:
    def __init__(self, settings_mail):
        self.settings = settings_mail

    @property
    def available(self):
        return self.settings is not None

    async def send(self, to, subject, text):
        if not self.available:
            raise Unavailable()
        await asyncio.to_thread(self._send, to, subject, text)

    def _send(self, to, subject, text):
        s = self.settings
        message = email.message.EmailMessage()
        message["From"] = s.sender
        message["To"] = to
        message["Subject"] = subject
        message["Date"] = email.utils.formatdate()
        message["Message-ID"] = email.utils.make_msgid(domain=s.sender.rpartition("@")[2] or None)
        message.set_content(text)
        # The default context checks the mail server's certificate and name.
        context = ssl.create_default_context()
        if s.security == "tls":
            server = smtplib.SMTP_SSL(s.host, s.port, timeout=TIMEOUT, context=context)
        else:
            server = smtplib.SMTP(s.host, s.port, timeout=TIMEOUT)
        with server:
            if s.security == "starttls":
                server.starttls(context=context)
            server.login(s.user, s.password)
            server.send_message(message)


# The token stands after "#", which a browser does not send to any server or proxy.
def confirm_link(web_name, token):
    return f"https://{web_name}/reset.html#confirm={token}"


def reset_link(web_name, token):
    return f"https://{web_name}/reset.html#reset={token}"


class Accounts:
    """The account steps that send mail. web_name is the configured web name."""

    def __init__(self, web_name):
        self.web_name = web_name

    async def _new_token(self, db, account_id, purpose, life, new_email=None):
        token, stored = security.new_token()
        # One live token per account and purpose: an older link stops working.
        await db.execute("DELETE FROM mail_tokens WHERE account_id = %s AND purpose = %s", (account_id, purpose))
        await db.execute("INSERT INTO mail_tokens (token_hash, account_id, purpose, new_email, expiry) "
                         "VALUES (%s, %s, %s, %s, %s)",
                         (stored, account_id, purpose, new_email, int(time.time()) + life))
        return token

    async def _mail(self, mailer, to, subject, text):
        """Sends and only logs a failure: what was asked for must not depend on the mail server."""
        try:
            await mailer.send(to, subject, text)
            return True
        except (OSError, smtplib.SMTPException) as error:
            log.warning("mail not sent: %s", error.__class__.__name__)
            return False

    async def send_confirmation(self, db, mailer, account_id):
        """Mails a confirmation link to the address that waits for one. False if there is none or no mail."""
        if not mailer.available:
            return False
        account = await data.account(db, account_id)
        if not account:
            return False
        pending = await self.pending_email(db, account_id)
        if pending is None and account["email_confirmed"]:
            return False
        token = await self._new_token(db, account_id, "confirm", CONFIRM_LIFE, pending)
        return await self._mail(
            mailer, pending or account["email"], "Confirm your e-mail address",
            f"Open this link to confirm the address of the account \"{account['username']}\" on "
            f"{self.web_name}:\n\n{confirm_link(self.web_name, token)}\n\n"
            "The link is good for 7 days. If you did not ask for this, ignore this mail: nothing happens.\n")

    async def pending_email(self, db, account_id):
        row = await db.fetchone("SELECT new_email FROM mail_tokens WHERE account_id = %s AND purpose = 'confirm' "
                                "AND new_email IS NOT NULL AND expiry > %s", (account_id, int(time.time())))
        return row["new_email"] if row else None

    async def change_email(self, db, mailer, account_id, new_email):
        """Returns "changed", "pending" or "taken". With mail set the old address stays until the new one is
        confirmed, and the answer does not tell whether the new one belongs to somebody else."""
        # Links sent to the old address must not outlive the change.
        await db.execute("DELETE FROM mail_tokens WHERE account_id = %s", (account_id,))
        if not mailer.available:
            try:
                await data.set_email(db, account_id, new_email, False)
            except dbmod.Duplicate:
                return "taken"
            return "changed"
        await self._new_token(db, account_id, "confirm", CONFIRM_LIFE, new_email)
        await self.send_confirmation(db, mailer, account_id)
        return "pending"

    async def request_reset(self, db, mailer, address, account_allows=None):
        """Sends what a reset request for this address calls for; says nothing about whether it exists."""
        if not mailer.available:
            raise Unavailable()
        row = await db.fetchone("SELECT id, username, email, email_confirmed, disabled, deleting FROM accounts "
                                "WHERE email = %s", (security.normal_email(address),))
        if not row or row["disabled"] or row["deleting"]:
            return
        if account_allows is not None and not account_allows(row["id"]):
            return
        if not row["email_confirmed"]:
            # Reset goes only to a confirmed address: this one gets the confirmation link first.
            token = await self._new_token(db, row["id"], "confirm", CONFIRM_LIFE)
            await self._mail(
                mailer, row["email"], "Confirm your e-mail address",
                f"A password reset was asked for on {self.web_name}. This address is not confirmed yet.\n\n"
                f"Open this link to confirm it, then ask for the reset again:\n\n"
                f"{confirm_link(self.web_name, token)}\n\n"
                "If you did not ask for this, ignore this mail: nothing happens.\n")
            return
        token = await self._new_token(db, row["id"], "reset", RESET_LIFE)
        await self._mail(
            mailer, row["email"], "Set a new password",
            f"Open this link to set a new password for the account \"{row['username']}\" on {self.web_name}:\n\n"
            f"{reset_link(self.web_name, token)}\n\n"
            "The link is good for 1 hour and works once. If you did not ask for this, ignore this mail.\n")

    async def _take(self, db, token, purpose):
        """Uses a token up: the row, or None. Deleting first makes sure it works only once."""
        stored = security.token_hash(token)
        row = await db.fetchone("SELECT account_id, new_email FROM mail_tokens WHERE token_hash = %s "
                                "AND purpose = %s AND expiry > %s", (stored, purpose, int(time.time())))
        if not row or not await db.execute("DELETE FROM mail_tokens WHERE token_hash = %s", (stored,)):
            return None
        return row

    async def apply_reset(self, db, token, password):
        """Sets the password and ends all sessions and app tokens. Returns the account's id, or None."""
        if not security.valid_password(password):
            return None
        # Looked up before the costly hash: a made up token costs one query. _take below still uses it up once.
        if not await db.fetchone("SELECT account_id FROM mail_tokens WHERE token_hash = %s AND purpose = 'reset' "
                                 "AND expiry > %s", (security.token_hash(token), int(time.time()))):
            return None
        hashed = await security.hash_password_async(password)
        row = await self._take(db, token, "reset")
        if not row:
            return None
        # One transaction: the account's row stays held until everything signed in with the old password has ended.
        async with db.transaction() as tx:
            await data.set_password_hash(tx, row["account_id"], hashed)
            await security.end_sessions_and_tokens(tx, row["account_id"])
        return row["account_id"]

    async def apply_confirm(self, db, token):
        """Confirms an address (a new one takes the old one's place). Returns the account's id, or None."""
        row = await self._take(db, token, "confirm")
        if not row:
            return None
        if row["new_email"] is None:
            await db.execute("UPDATE accounts SET email_confirmed = TRUE WHERE id = %s", (row["account_id"],))
            return row["account_id"]
        try:
            await data.set_email(db, row["account_id"], row["new_email"], True)
        except dbmod.Duplicate:
            return None
        await db.execute("DELETE FROM mail_tokens WHERE account_id = %s", (row["account_id"],))
        return row["account_id"]

    async def account_exists_notice(self, mailer, address):
        """For a sign-up with an address that has an account (design 5.3)."""
        await self._mail(
            mailer, address, "You already have an account",
            f"Somebody tried to sign up on {self.web_name} with this address, which already has an account.\n"
            f"If that was you, sign in or set a new password at https://{self.web_name}/signin.html\n"
            "If it was not you, nothing has happened.\n")
