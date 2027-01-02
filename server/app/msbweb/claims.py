# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Claims: a link line waiting for the dongle it is pasted into.

"Add a dongle" and "Sign up" each make a one time token that the website shows inside a link line. The dongle sends it
with its own login name and secret; the token's account (or the sign-up that is waiting) gets that dongle. All of it is
in memory, and of a token only the SHA-256 of its 16 bytes is kept. A token lives 30 minutes; a used one is remembered
30 minutes more, so that a dongle that lost the "done" answer can ask again.
"""
import asyncio
import base64
import hashlib
import logging
import re
import secrets
import time
from dataclasses import dataclass

from msbweb import data, db as dbmod, limits, locks
from msbweb.broker import BrokerError
from msbweb.devices import LinkedElsewhere, TooMany

log = logging.getLogger("msbweb.claims")

TOKEN_LIFE = 1800   # an unused token waits this long
DONE_KEPT = 1800    # how long a used or an ended token is told apart from an unknown one
STATUS_KEPT = 300   # how long a page can still ask how its claim ended
DAY = 86400

# RFC 4648 base32 of 16 bytes without padding: 26 characters, the last one's two lowest bits zero.
_TOKEN = re.compile(r"[A-Z2-7]{25}[AEIMQUY4]")

UNMATCHED = "no dongle used this line within 30 minutes: make a new one"
REPLACED = "a newer line replaced this one"
# One text for a user name and for an e-mail address in use: it does not say which.
NOT_CREATED = ("Could not create this account. If you already have one, sign in. Otherwise choose another user name, "
               "make a new line and paste it into the dongle.")
NOT_ALLOWED = "this account cannot add dongles"
ENDED = "this line has ended: make a new one"
CANCELLED = "this line was cancelled"
LINKING = "a dongle is linking with this line"
FAILED = "could not link the dongle, paste the line into it again"
LINKED = ("This dongle is linked to another account. Its owner has to remove it there first, or ask the "
          "administrator. Then make a new line.")
CLOSED = "sign-up is closed on this server"
DAILY = "no more new accounts from your address today"
DAILY_SERVER = "this server takes no more new accounts today"


class Refused(Exception):
    def __init__(self, http_status, text):
        super().__init__(text)
        self.http_status, self.text = http_status, text


def new_token():
    """A token as a link line carries it, and the hash it is known by."""
    raw = secrets.token_bytes(16)
    return base64.b32encode(raw).decode("ascii").rstrip("="), hashlib.sha256(raw).hexdigest()


def token_hash(text):
    """The hash of a token in either case, or None if the text is not one."""
    if not isinstance(text, str) or not text.isascii():
        return None
    text = text.upper()
    if not _TOKEN.fullmatch(text):
        return None
    return hashlib.sha256(base64.b32decode(text + "======")).hexdigest()


def link_line(connection_line, token):
    """msb2;<dongle name>;<broker port>;<sign-up port>;<server key>;<spare key>;<token>, from the stored connection
    line msb1;<name>;<broker port>;<sign-up port>;<key>[;<spare>]. Always seven parts: the spare may be empty."""
    parts = connection_line.strip().split(";")
    spare = parts[5] if len(parts) > 5 else ""
    return ";".join(["msb2", *parts[1:5], spare, token])


@dataclass
class Claim:
    ref: str
    token_hash: str
    created: float
    account_id: int | None = None      # "Add a dongle"
    session_id: bytes | None = None    # the session or app token that asked for the line
    user: str | None = None            # sign-up
    email: str | None = None
    password_hash: str | None = None
    created_hash: str | None = None    # the password hash a sign-up's account was made with
    address: str | None = None
    state: str = "waiting"             # waiting, done, refused
    text: str | None = None            # why it was refused, or why the last try did not link while it still waits
    ended: float | None = None
    dongle: str | None = None          # the linked dongle's reference
    created_account: int | None = None  # the account a sign-up made
    signed_in: bool = False            # the sign-up page has had its session, or may not have one any more
    new_account: int | None = None     # the row a sign-up's binding has inserted, linked or not yet
    revoked: bool = False              # the authority that made it is gone while a binding runs
    logged: int | None = None          # the time of the entry this sign-up has in signup_log
    network: str | None = None          # the sign-up's IPv4 /24 or IPv6 /48: what refused ones are counted by

    @property
    def signup(self):
        return self.user is not None

    def end(self, state, text, now):
        self.state, self.text, self.ended = state, text, now
        self.password_hash = None


class Claims:
    def __init__(self, db, devices, mailer, accounts, clock=time.monotonic):
        self.db, self.devices, self.mailer, self.accounts, self.clock = db, devices, mailer, accounts, clock
        self.waiting = {}       # token hash -> Claim
        self.in_progress = {}   # token hash -> (Claim, key)
        self.finished = {}      # key = (login, token hash, hash of the secret) -> (user name, expiry)
        self.failed = {}        # key -> expiry: this attempt did not link; its token is not used up
        self.linked = {}        # key -> expiry: the dongle is linked to another account
        self._daily = asyncio.Lock()   # counting and entering a new account is one step
        self._probes = limits.new("signup_probe_address")      # refused for a name or address in use, by network
        self._probes_all = limits.new("signup_probe_server")   # and by everybody
        self._probing = asyncio.Lock()   # looking a name up and counting its refusal is one step
        self.used = {}          # token hash -> expiry
        self.expired = {}       # token hash -> expiry: ended without having linked a dongle
        self._refs = {}         # ref -> Claim
        self._tasks = set()
        self._leftover = set()  # accounts of failed sign-ups that the database could not delete yet

    def _expire(self):
        now = self.clock()
        for claim in list(self.waiting.values()):
            if now - claim.created >= TOKEN_LIFE:
                self._end(claim, UNMATCHED)
        for ref, claim in list(self._refs.items()):
            if claim.ended is not None and now - claim.ended >= STATUS_KEPT:
                del self._refs[ref]
        for key, (_, expiry) in list(self.finished.items()):
            if now >= expiry:
                del self.finished[key]
        for store in (self.failed, self.linked, self.used, self.expired):
            for key, expiry in list(store.items()):
                if now >= expiry:
                    del store[key]

    def _end(self, claim, text):
        """A waiting claim ends without a dongle."""
        now = self.clock()
        self.waiting.pop(claim.token_hash, None)
        self.expired[claim.token_hash] = now + DONE_KEPT
        claim.end("refused", text, now)

    def _add(self, claim):
        """The checks and the insert, with nothing in between that yields to other requests."""
        self._expire()
        waiting = list(self.waiting.values())
        if claim.signup:
            # The same person signing up again replaces their waiting line; anybody else from that address waits.
            here = [other for other in waiting if other.signup and other.address == claim.address]
            if not all(self._same_person(other, claim) for other in here):
                raise Refused(429, "a sign-up from here is already waiting for its dongle")
            if sum(other.signup for other in waiting) - len(here) >= limits.number("signups_waiting_total"):
                raise Refused(503, "too many sign-ups are waiting, try again in a few minutes")
            for other in here:
                self._end(other, REPLACED)
        else:
            # "Add a dongle" again replaces the account's waiting line.
            for other in waiting:
                if other.account_id == claim.account_id:
                    self._end(other, REPLACED)
            if sum(not other.signup for other in self.waiting.values()) >= limits.number("adds_waiting_total"):
                raise Refused(503, "too many dongles are being added, try again in a few minutes")
        self.waiting[claim.token_hash] = claim
        self._refs[claim.ref] = claim

    @staticmethod
    def _same_person(one, other):
        return (one.user.lower(), one.email) == (other.user.lower(), other.email)

    async def add_signup(self, user, email, password_hash, address, network):
        """(reference, token). No account exists until a dongle links with the token. address is the visitor
        (limits.client_key), network the wider one the visitor is in (limits.network_prefix)."""
        # Before the name is looked up: a closed server tells nobody which names exist.
        if not await data.signup_open(self.db):
            raise Refused(403, CLOSED)
        await self._check_daily(address)
        self._check_probes(network)
        await self.drop_leftovers()
        # The name is not looked up here: no form learns whether an account exists without a dongle.
        token, hashed = new_token()
        claim = Claim(secrets.token_hex(16), hashed, self.clock(), user=user, email=email,
                      password_hash=password_hash, address=address, network=network)
        self._add(claim)
        return claim.ref, token

    async def add_dongle(self, account_id, session_id):
        """(reference, token) for a signed-in account."""
        account = await data.account(self.db, account_id)
        if not account or account["disabled"] or account["deleting"]:
            raise Refused(403, NOT_ALLOWED)
        token, hashed = new_token()
        claim = Claim(secrets.token_hex(16), hashed, self.clock(), account_id=account_id, session_id=session_id)
        self._add(claim)
        return claim.ref, token

    def claim(self, ref):
        self._expire()
        return self._refs.get(ref)

    def status(self, ref):
        claim = self.claim(ref)
        return None if claim is None else {"state": claim.state, "text": claim.text}

    def cancel(self, ref):
        """A waiting sign-up is given up; its reference is the authority. False if there is none to give up,
        Refused while a dongle is linking with it."""
        claim = self.claim(ref)
        if claim is None or not claim.signup or claim.state != "waiting":
            return False
        if claim.token_hash in self.in_progress:
            raise Refused(409, LINKING)
        self._end(claim, CANCELLED)
        return True

    def _revoke(self, matches, text):
        for claim in list(self.waiting.values()):
            if matches(claim):
                self._end(claim, text)
        for claim, _ in self.in_progress.values():
            if matches(claim):
                claim.revoked = True

    def end_for_account(self, account_id):
        """Password change or reset, sign-out of all sessions, disable, delete: the account's tokens end."""
        self._revoke(lambda claim: claim.account_id == account_id, ENDED)
        # The page of the sign-up that made this account gets no session for it any more.
        for claim in self._refs.values():
            if claim.new_account == account_id:
                claim.signed_in = True

    def end_for_credential(self, session_id):
        """Sign-out, or an app token removed: the tokens it asked for end."""
        self._revoke(lambda claim: claim.session_id == session_id, ENDED)

    def forget(self, login, ref=None):
        """The dongle's row is removed or moved: its finished matches go."""
        for store in (self.finished, self.failed, self.linked):
            for key in [k for k in store if k[0] == login]:
                del store[key]

    def match(self, login, secret_hex, hashed_token):
        """One request of a dongle. Returns (state, more): ("waiting", None), ("done", user name) or
        ("refused", "used" | "expired" | "unknown" | "busy"). Never yields (design 5.3, step 2). A dongle that is
        linked to another account hears "busy", which its firmware shows as "see the website"; the website says why."""
        self._expire()
        key = (login, hashed_token, hashlib.sha256(secret_hex.encode("ascii")).digest())
        if key in self.finished:
            return "done", self.finished[key][0]
        if key in self.failed or key in self.linked:
            return "refused", "busy"
        if hashed_token in self.in_progress:
            # The same dongle asks while its binding runs; any other one is too late.
            return ("waiting", None) if self.in_progress[hashed_token][1][0] == login else ("refused", "used")
        if hashed_token in self.used:
            return "refused", "used"
        claim = self.waiting.pop(hashed_token, None)
        if claim is not None:
            self.in_progress[hashed_token] = (claim, key)
            claim.text = None
            # Its own task: it goes on when the dongle gives up and closes.
            task = asyncio.create_task(self._bind(claim, login, secret_hex, key))
            self._tasks.add(task)
            task.add_done_callback(self._tasks.discard)
            return "waiting", None
        return "refused", "expired" if hashed_token in self.expired else "unknown"

    async def settle(self):
        """Waits for the bindings that are running."""
        while self._tasks:
            await asyncio.gather(*list(self._tasks), return_exceptions=True)

    async def _check_daily(self, address):
        """Raises Refused when this address, or everybody together, has made its new accounts of the last day."""
        since = int(time.time()) - DAY
        row = await self.db.fetchone(
            "SELECT COUNT(*) AS everybody, COALESCE(SUM(address = %s), 0) AS own FROM signup_log WHERE at > %s",
            (address, since))
        if int(row["own"]) >= limits.number("signup_daily"):
            raise Refused(429, DAILY)
        if int(row["everybody"]) >= limits.number("signup_daily_server"):
            raise Refused(429, DAILY_SERVER)

    def _check_probes(self, network):
        """Refused sign-ups are counted apart from new accounts, so that they close sign-up to nobody else: a network
        with three of them waits, and once everybody together has had twenty, so does every network with one."""
        now = self.clock()
        if self._probes.full(network, now):
            raise Refused(429, DAILY)
        if self._probes_all.full("all", now) and self._probes.held(network, now):
            raise Refused(429, DAILY_SERVER)

    def _probed(self, network):
        now = self.clock()
        self._probes.add(network, now)
        self._probes_all.add("all", now)

    async def _notice(self, email):
        """The mail to an address that has an account. A task of its own, outside the lock: how long the mail server
        takes must neither tell a used address from a used name nor hold up another sign-up."""
        try:
            await self.accounts.account_exists_notice(self.mailer, email)
        except Exception:
            log.exception("the notice to an address in use was not sent")

    async def _enter_signup(self, claim):
        """Counts the account that is about to be made, so that a restart of the web app does not lift the cap."""
        async with self._daily:
            await self._check_daily(claim.address)
            at = int(time.time())
            await self.db.execute("INSERT INTO signup_log (at, address) VALUES (%s, %s)", (at, claim.address))
            claim.logged = at

    async def _give_back(self, claim):
        """A sign-up that did not link gives its place of the day back."""
        at, claim.logged = claim.logged, None
        try:
            await self.db.execute("DELETE FROM signup_log WHERE at = %s AND address = %s LIMIT 1",
                                  (at, claim.address))
        except dbmod.Unavailable:
            log.warning("the place of a failed sign-up is kept until tomorrow")

    async def _create_account(self, claim):
        """The new account's id; raises Refused when sign-up is closed or the name or the address is in use."""
        if not await data.signup_open(self.db):
            raise Refused(403, CLOSED)
        async with self._probing:
            self._check_probes(claim.network)
            if await self.db.fetchone("SELECT id FROM accounts WHERE username = %s", (claim.user,)):
                self._probed(claim.network)
                raise Refused(409, NOT_CREATED)
            if await self.db.fetchone("SELECT id FROM accounts WHERE email = %s", (claim.email,)):
                self._probed(claim.network)
                if self.mailer.available:
                    task = asyncio.create_task(self._notice(claim.email))
                    self._tasks.add(task)
                    task.add_done_callback(self._tasks.discard)
                raise Refused(409, NOT_CREATED)
            try:
                return await self.db.insert(
                    "INSERT INTO accounts (username, email, password_hash, created, signup_pending) "
                    "VALUES (%s, %s, %s, %s, TRUE)",
                    (claim.user, claim.email, claim.password_hash, int(time.time())))
            except dbmod.Duplicate:
                # Taken between the two queries above and this insert.
                self._probed(claim.network)
                raise Refused(409, NOT_CREATED) from None

    async def _bind(self, claim, login, secret_hex, key):
        """Binds the dongle to the claim's account. The token is used up only when that has worked."""
        created = None
        try:
            account_id = claim.account_id
            # A taken dongle makes no account. The check that counts is the one under the login's lock.
            row = await self.devices.row_by_login(login)
            if row and row.state in ("linked", "needs_key") and (claim.signup or row.account_id != account_id):
                raise LinkedElsewhere()
            if claim.signup:
                await self._enter_signup(claim)
                account_id = created = await self._create_account(claim)
                claim.new_account, claim.signed_in = created, False
            async with locks.account(account_id):
                account = await data.account(self.db, account_id)
                if claim.revoked or not account or account["disabled"] or account["deleting"]:
                    raise Refused(403, ENDED if claim.revoked else NOT_ALLOWED)
                ref = await self.devices.move_and_add(login, secret_hex, account_id)
                now = self.clock()
                self.finished[key] = (account["username"], now + DONE_KEPT)
                self.used[claim.token_hash] = now + DONE_KEPT
            claim.dongle, claim.created_account, claim.created_hash = ref, created, claim.password_hash
            claim.end("done", None, self.clock())
        except Refused as refused:
            # This claim cannot work any more: the dongle's next request answers "expired".
            self._end(claim, refused.text)
            await self._drop(created)
        except LinkedElsewhere:
            self.linked[key] = self.clock() + DONE_KEPT
            self._end(claim, LINKED)
            await self._drop(created)
        except TooMany as error:
            await self._try_again(claim, key, str(error), created)
        except (BrokerError, *dbmod.Unavailable) as error:
            log.warning("linking a dongle failed: %s", error.__class__.__name__)
            await self._try_again(claim, key, FAILED, created)
        except Exception:
            log.exception("linking a dongle failed")
            await self._try_again(claim, key, FAILED, created)
        finally:
            if claim.logged is not None and claim.state != "done":
                await self._give_back(claim)
            self.in_progress.pop(claim.token_hash, None)
        if claim.state == "done" and created is not None:
            # Apart from the binding: a confirmation that cannot be sent must not undo a linked dongle's account.
            try:
                await self.accounts.send_confirmation(self.db, self.mailer, created)
            except Exception:
                log.exception("the confirmation of a new account was not sent")

    async def _try_again(self, claim, key, text, created):
        """A binding that may work later: the dongle is told so, the token stays good and the page shows why.
        A claim that ended meanwhile does not wait again, and its dongle hears "expired"."""
        await self._drop(created)
        waiting = self.waiting.values()
        if claim.signup:
            newer = any(other.signup and other.address == claim.address and self._same_person(claim, other)
                        for other in waiting)
        else:
            newer = any(other.account_id == claim.account_id for other in waiting)
        if claim.revoked:
            self._end(claim, ENDED)
        elif newer:
            self._end(claim, REPLACED)
        else:
            self.failed[key] = self.clock() + DONE_KEPT
            claim.text = text
            self.waiting[claim.token_hash] = claim

    async def _drop(self, account_id):
        """A sign-up whose dongle could not be linked leaves no account behind, so the person can try again."""
        if account_id is None:
            return
        self._leftover.add(account_id)
        await self.drop_leftovers()

    async def drop_leftovers(self):
        """Deletes the accounts of failed sign-ups; what the database cannot do now is tried again later. An account
        that has a linked dongle by then is somebody's and stays.

        A sign-up that a stop of the web app cut off is known by its mark in the database alone. It goes once it is
        as old as a token may get."""
        delete = ("DELETE FROM accounts WHERE {} AND NOT EXISTS "
                  "(SELECT 1 FROM devices WHERE account_id = accounts.id AND state = 'linked')")
        try:
            await self.db.execute(delete.format("signup_pending AND created <= %s"), (int(time.time()) - TOKEN_LIFE,))
            for account_id in list(self._leftover):
                await self.db.execute(delete.format("id = %s"), (account_id,))
                self._leftover.discard(account_id)
        except dbmod.Unavailable:
            log.warning("an account of a failed sign-up is left without a dongle for now")
