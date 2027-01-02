# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The web app's limits (design 9.5). The counters are in memory: restarting the web app lifts them."""
import collections
import ipaddress
import math

# Every web app row of the table in design 9.5.
# ("window", count, seconds): at most count in that time. ("bucket", rate per second, burst). ("max", number).
LIMITS = {
    "signin_address": ("window", 10, 900),
    "signin_account_address": ("window", 5, 900),
    # Wrong passwords with one device cookie, after which it no longer counts as known.
    "device_wrong": ("window", 10, 900),
    # Link lines: sign-ups (anyone) and "Add a dongle" (signed in) are counted apart, so that a flood of one cannot
    # block the other.
    "signup_address": ("window", 5, 600),
    "add_address": ("window", 5, 600),
    "signups_waiting_total": ("max", 1000),
    "adds_waiting_total": ("max", 1000),
    "hashing_at_once": ("max", 2),
    "reset_mail_account": ("window", 3, 3600),
    "reset_mail_address": ("window", 5, 3600),
    "confirm_mail_account": ("window", 3, 3600),
    "reset_token_address": ("window", 10, 900),
    # New accounts in 24 hours, by one address and by all of them.
    "signup_daily": ("max", 3),
    "signup_daily_server": ("max", 20),
    # Sign-ups refused because the user name or the address is in use, in 24 hours (claims.py).
    "signup_probe_address": ("window", 3, 86400),
    "signup_probe_server": ("window", 20, 86400),
    # The present password asked again: per session or app token (the 5th failure ends it) and per account.
    "password_credential": ("window", 5, 900),
    "password_account": ("window", 20, 900),
    "second_factor_account": ("window", 5, 900),
    # Wrong time codes of one account in a day, kept in the database (data.py).
    "second_factor_day": ("max", 30),
    "email_change_account": ("window", 5, 3600),
    "dongles_per_account": ("max", 20),
    "dongles_per_server": ("max", 2000),
    "api_per_credential": ("window", 120, 60),
    "body_bytes": ("max", 16384),
    "sockets_per_account": ("max", 8),
    "watch_per_credential": ("window", 60, 60),
    "commands_account": ("bucket", 30 / 60, 10),
    "messages_per_minute": ("max", 150),
    "messages_flood": ("max", 600),
    "flood_block_seconds": ("max", 900),
    # Automations (the automations design, sections 7.7, 8 and 11).
    "automations_per_dongle": ("max", 20),
    "automations_per_account": ("max", 100),
    "automation_commands_dongle": ("window", 12, 3600),
    "automation_commands_server": ("bucket", 10, 10),
    "power_change_gap": ("max", 300),
    "push_per_account": ("max", 8),
    "notices_kept": ("max", 100),
    "notices_hour": ("window", 20, 3600),
    "notice_mail_day": ("window", 10, 86400),
    "push_test_account": ("window", 5, 3600),
}


class Window:
    """At most `count` events per key in any `seconds`."""

    def __init__(self, count, seconds):
        self.count, self.seconds = count, seconds
        self._events = {}
        self._swept = 0.0

    def _recent(self, key, now):
        events = self._events.get(key)
        if events is None:
            return None
        while events and now - events[0] >= self.seconds:
            events.popleft()
        if not events:
            del self._events[key]
            return None
        return events

    def full(self, key, now):
        """Whether one more would be too many. Counts nothing."""
        events = self._recent(key, now)
        return events is not None and len(events) >= self.count

    def held(self, key, now):
        """How many events of the key are counted."""
        events = self._recent(key, now)
        return len(events) if events else 0

    def add(self, key, now):
        self._sweep(now)
        self._events.setdefault(key, collections.deque()).append(now)

    def remove(self, key, stamp):
        """Takes one counted event back. One that has run out already is left as it is."""
        events = self._events.get(key)
        if events is None:
            return
        try:
            events.remove(stamp)
        except ValueError:
            return
        if not events:
            del self._events[key]

    def clear(self, key):
        self._events.pop(key, None)

    def allow(self, key, now):
        """Counts one event if the limit leaves room for it."""
        if self.full(key, now):
            return False
        self.add(key, now)
        return True

    def _sweep(self, now):
        # Keys that nobody uses any more are dropped once per window, so memory stays bounded.
        if now - self._swept >= self.seconds:
            self._swept = now
            for key in list(self._events):
                self._recent(key, now)


class Bucket:
    """`burst` events at once, refilled at `rate` a second."""

    def __init__(self, rate, burst):
        self.rate, self.burst = rate, burst
        self._state = {}
        self._swept = 0.0

    def allow(self, key, now):
        level, then = self._state.get(key, (self.burst, now))
        level = min(self.burst, level + (now - then) * self.rate)
        allowed = level >= 1
        self._state[key] = (level - 1 if allowed else level, now)
        if now - self._swept >= self.burst / self.rate:
            self._swept = now
            # A bucket left alone this long is full again: the same as one that was never there.
            for old, (_, seen) in list(self._state.items()):
                if now - seen >= self.burst / self.rate:
                    del self._state[old]
        return allowed


class Ticket:
    """One sign-in that Slowdown let in. Exactly one of wrong() and release() counts; later calls do nothing."""

    def __init__(self, owner, state, prefixes, key, stamp):
        self._owner, self._state, self._prefixes, self._key, self._stamp = owner, state, prefixes, key, stamp
        self._open = True

    def wrong(self, now):
        """The password or the code was wrong. True the first time the account's delay reaches its longest."""
        if not self._open:
            return False
        self._open = False
        state = self._state
        state.flying -= 1
        state.failures += 1
        state.last_wrong = now
        if state.failures >= self._owner.SHARED_FREE + len(self._owner.DELAYS) - 1 and not state.warned:
            state.warned = True
            return True
        return False

    def release(self):
        """Nothing was wrong: the place is given back, and a free try with it."""
        if not self._open:
            return
        self._open = False
        self._state.flying -= 1
        if self._stamp is not None:
            stamps = self._prefixes.get(self._key)
            if stamps and self._stamp in stamps:
                stamps.remove(self._stamp)


class _Guessed:
    def __init__(self):
        self.failures = 0     # wrong passwords or codes of devices the account does not know
        self.flying = 0       # let in and not yet judged
        self.last_wrong = 0.0
        self.slot_at = 0.0    # before this no further try that is not free
        self.warned = False


class Slowdown:
    """A delay shared by all devices an account does not know. Never a lock-out: every network (IPv4 /24, IPv6 /48)
    has FREE_TRIES tries at an account in PREFIX_SECONDS that are judged at once. Further tries are let in at once
    while fewer than SHARED_FREE were wrong or are being judged, and then one per delay. An hour without a wrong one
    forgets the count. A full table forgets its oldest entry, which makes that network or name free again. Names that
    match no account have tables of their own, so that inventing them forgets nothing about an account."""

    FREE_TRIES, PREFIX_SECONDS = 3, 86400
    SHARED_FREE, DELAYS = 5, (2, 4, 8, 16, 32, 60)
    FORGET = 3600
    UNKNOWN_CAP, PREFIX_CAP = 1000, 20000

    def __init__(self):
        self._accounts = {}   # account id -> _Guessed; bounded by the number of accounts
        self._names = collections.OrderedDict()   # entered name that matches no account -> _Guessed
        self._prefixes = {True: collections.OrderedDict(), False: collections.OrderedDict()}

    def forgive(self, account_id):
        """The account's owner has shown themselves (a known device signed in, or the password was reset by mail):
        the shared delay starts over. Tries in flight stay counted, and each network's free tries stay used."""
        state = self._accounts.get(account_id)
        if state:
            state.failures, state.slot_at, state.warned = 0, 0.0, False

    def enter(self, key, account, prefix, now):
        """(ticket, 0) or (None, seconds to wait). key is the account's id, or with account False the entered name.
        Never yields, so that requests in flight together cannot pass together."""
        table = self._accounts if account else self._names
        state = table.get(key)
        if state is None or (not state.flying and now - state.last_wrong >= self.FORGET):
            state = table[key] = _Guessed()
        if not account:
            table.move_to_end(key)
            while len(table) > self.UNKNOWN_CAP:
                table.popitem(last=False)
        prefixes, pair = self._prefixes[account], (key, prefix)
        stamps = prefixes.get(pair) or collections.deque()
        while stamps and now - stamps[0] >= self.PREFIX_SECONDS:
            stamps.popleft()
        stamp = None
        if len(stamps) < self.FREE_TRIES:
            stamp = now
            stamps.append(stamp)
            prefixes[pair] = stamps
            prefixes.move_to_end(pair)
            while len(prefixes) > self.PREFIX_CAP:
                prefixes.popitem(last=False)
        else:
            before = state.failures + state.flying
            if before >= self.SHARED_FREE and now < state.slot_at:
                return None, max(1, math.ceil(state.slot_at - now))
            if before + 1 >= self.SHARED_FREE:
                state.slot_at = now + self.DELAYS[min(before + 1 - self.SHARED_FREE, len(self.DELAYS) - 1)]
        state.flying += 1
        return Ticket(self, state, prefixes, pair, stamp), 0


class Recent:
    """(account id, address) pairs seen in the last `seconds`, at most `cap` of them, in memory."""

    def __init__(self, seconds, cap):
        self.seconds, self.cap = seconds, cap
        self._seen = collections.OrderedDict()

    def add(self, key, now):
        self._seen[key] = now
        self._seen.move_to_end(key)
        while len(self._seen) > self.cap:
            self._seen.popitem(last=False)

    def forget(self, account_id):
        for key in [k for k in self._seen if k[0] == account_id]:
            del self._seen[key]

    def has(self, key, now):
        then = self._seen.get(key)
        return then is not None and now - then < self.seconds


def network_prefix(address):
    """The network a visitor is in: an IPv4 /24, or an IPv6 /48."""
    try:
        parsed = ipaddress.ip_address(address)
    except ValueError:
        return "unknown"
    if parsed.version == 6 and parsed.ipv4_mapped:
        parsed = parsed.ipv4_mapped
    return str(ipaddress.ip_network((parsed, 24 if parsed.version == 4 else 48), strict=False))


def new(name):
    """A fresh counter for a row of LIMITS."""
    kind, first, *rest = LIMITS[name]
    if kind == "window":
        return Window(first, rest[0])
    if kind == "bucket":
        return Bucket(first, rest[0])
    raise ValueError(f"{name} is a plain number")


def number(name):
    return LIMITS[name][1]


def client_key(address):
    """What a visitor is counted by: an IPv4 address, or the first 64 bits of an IPv6 one."""
    try:
        parsed = ipaddress.ip_address(address)
    except ValueError:
        return "unknown"
    if parsed.version == 4:
        return str(parsed)
    if parsed.ipv4_mapped:
        return str(parsed.ipv4_mapped)
    return str(ipaddress.ip_network((int(parsed) >> 64 << 64, 64)))
