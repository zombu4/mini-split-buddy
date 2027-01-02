# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""One lock per account and one per dongle login name (design 6.3, 9.3), and one per dongle for its automations.

Order: an account's lock first, then a login name's. No step takes an account lock while it holds a login lock. The
automations' lock of a dongle (its ref) is taken before a login name's lock and never after one, and after an
account's lock. The lock of a dongle's run time count is held for database steps alone, with no other lock taken inside; a filter
reset takes it inside the dongle's automations lock.
"""
import asyncio
import contextlib

# key -> [lock, number of holders and waiters]. An entry is dropped when nobody uses it.
_locks = {}


@contextlib.asynccontextmanager
async def _held(key):
    entry = _locks.setdefault(key, [asyncio.Lock(), 0])
    entry[1] += 1
    try:
        async with entry[0]:
            yield
    finally:
        entry[1] -= 1
        if not entry[1]:
            _locks.pop(key, None)


def account(account_id):
    return _held(("account", account_id))


def login(name):
    return _held(("login", name))


def dongle(ref):
    """Held while a dongle's rules fire or its waiting settings are sent."""
    return _held(("dongle", ref))


def run_hours(ref):
    """Held while a dongle's run time count is stored or started again."""
    return _held(("run_hours", ref))
