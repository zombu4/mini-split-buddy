# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Every counting row of design 9.5: the call after the limit is refused and allowed again later."""
import unittest

import tests  # noqa: F401  (puts the web app on the path)
from msbweb import limits


class Limits(unittest.TestCase):
    def test_windows(self):
        rows = [n for n, spec in limits.LIMITS.items() if spec[0] == "window"]
        self.assertEqual(set(rows), {"signin_address", "signin_account_address", "signup_address",
                                     "add_address", "reset_mail_account", "reset_mail_address", "confirm_mail_account",
                                     "api_per_credential", "reset_token_address", "password_credential",
                                     "password_account", "second_factor_account", "email_change_account", "device_wrong",
                                     "signup_probe_address", "signup_probe_server", "automation_commands_dongle",
                                     "notices_hour", "notice_mail_day", "push_test_account", "watch_per_credential"})
        for name in rows:
            with self.subTest(name):
                _, count, seconds = limits.LIMITS[name]
                window = limits.new(name)
                self.assertTrue(all(window.allow("k", 100.0) for _ in range(count)))
                self.assertFalse(window.allow("k", 100.0 + seconds - 1))
                self.assertTrue(window.allow("other", 100.0))
                self.assertTrue(window.allow("k", 100.0 + seconds))

    def test_bucket(self):
        bucket = limits.new("commands_account")
        self.assertTrue(all(bucket.allow(1, 0.0) for _ in range(10)))
        self.assertFalse(bucket.allow(1, 0.0))
        self.assertTrue(bucket.allow(1, 2.0))   # 30 a minute: one more after two seconds
        self.assertFalse(bucket.allow(1, 2.0))

    def test_plain_numbers(self):
        expected = {"signups_waiting_total": 1000, "adds_waiting_total": 1000, "hashing_at_once": 2,
                    "dongles_per_account": 20, "dongles_per_server": 2000, "body_bytes": 16384,
                    "sockets_per_account": 8, "messages_per_minute": 150, "messages_flood": 600,
                    "flood_block_seconds": 900, "automations_per_dongle": 20, "automations_per_account": 100,
                    "power_change_gap": 300, "push_per_account": 8, "notices_kept": 100}
        for name, value in expected.items():
            self.assertEqual(limits.number(name), value, name)

    def test_ipv6_is_counted_by_its_first_64_bits(self):
        a = limits.client_key("2001:db8:1:2:aaaa::1")
        self.assertEqual(a, limits.client_key("2001:db8:1:2:bbbb::2"))
        self.assertNotEqual(a, limits.client_key("2001:db8:1:3::1"))
        self.assertEqual(limits.client_key("::ffff:192.0.2.1"), "192.0.2.1")
        self.assertEqual(limits.client_key("rubbish"), "unknown")

    def test_account_limit_does_not_lock_the_account_for_others(self):
        window = limits.new("signin_account_address")
        for _ in range(5):
            window.add(("alice", "192.0.2.1"), 0.0)
        self.assertTrue(window.full(("alice", "192.0.2.1"), 1.0))
        self.assertFalse(window.full(("alice", "192.0.2.2"), 1.0))


class Slow(unittest.TestCase):
    """The delay per account: limits.Slowdown. Every try here is a wrong password unless it says otherwise."""

    def setUp(self):
        self.slow = limits.Slowdown()

    def wrong(self, now, key=1, prefix="a", account=True):
        """The seconds to wait, or 0 where the try was let in (and was wrong)."""
        ticket, wait = self.slow.enter(key, account, prefix, now)
        if ticket:
            ticket.wrong(now)
        return wait

    def test_the_delay_series(self):
        self.assertEqual([self.wrong(100.0) for _ in range(5)], [0] * 5)
        now = 100.0
        for delay in (2, 4, 8, 16, 32, 60, 60):
            self.assertEqual(self.wrong(now + delay - 1), 1, delay)
            now += delay
            self.assertEqual(self.wrong(now), 0, delay)

    def test_three_free_tries_for_each_network_a_day(self):
        for number in range(20):   # twenty networks, all judged at once
            self.assertEqual([self.wrong(100.0, prefix=number) for _ in range(3)], [0] * 3, number)
        # The first try that is not free is let in and takes the slot; the next one waits the longest delay.
        self.assertEqual([self.wrong(100.0, prefix=0), self.wrong(100.0, prefix=1)], [0, 60])
        self.assertEqual(self.wrong(100.0, prefix="new"), 0)
        # Free again a day later, and the count was forgotten after an hour.
        self.assertEqual([self.wrong(100.0 + 86400, prefix=0) for _ in range(5)], [0] * 5)

    def test_an_hour_without_a_wrong_one_forgets(self):
        for _ in range(5):
            self.wrong(100.0)
        self.assertEqual(self.wrong(101.0), 1)
        self.assertEqual([self.wrong(3700.0) for _ in range(2)], [0, 0])

    def test_tries_in_flight_are_counted(self):
        let_in = [self.slow.enter(1, True, "a", 100.0)[0] for _ in range(50)]
        self.assertEqual(len([t for t in let_in if t]), 5)
        for ticket in filter(None, let_in):
            ticket.release()
        # Nothing was wrong: the free tries and the count are as before.
        self.assertEqual([self.wrong(100.0) for _ in range(3)], [0] * 3)

    def test_a_good_one_does_not_reopen_and_is_not_counted(self):
        for _ in range(5):
            self.wrong(100.0)
        ticket, wait = self.slow.enter(1, True, "b", 100.0)   # another network: free
        self.assertEqual(wait, 0)
        ticket.release()
        self.assertEqual(self.wrong(100.0), 2)

    def test_the_longest_delay_is_told_once(self):
        told, now = [], 100.0
        for number in range(14):
            ticket, _ = self.slow.enter(1, True, number, now)
            told.append(ticket.wrong(now))
        self.assertEqual(told, [False] * 9 + [True] + [False] * 4)

    def test_memory_is_bounded_and_a_forgotten_entry_is_free(self):
        self.slow.UNKNOWN_CAP, self.slow.PREFIX_CAP = 5, 8
        for _ in range(6):
            self.wrong(100.0)
        for number in range(100):
            self.wrong(100.0, key="name%d" % number, account=False, prefix=number)
        self.assertEqual(len(self.slow._names), 5)
        self.assertEqual(len(self.slow._prefixes[False]), 8)
        # Invented names pushed nothing of an account out.
        self.assertEqual(self.wrong(100.0), 2)
        for number in range(20):
            self.wrong(100.0, key=2, prefix=number)
        self.assertEqual(len(self.slow._prefixes[True]), 8)
        self.assertEqual(self.wrong(100.0), 0)   # its network's entry was the oldest: free, never refused

    def test_networks(self):
        self.assertEqual(limits.network_prefix("192.0.2.7"), limits.network_prefix("192.0.2.200"))
        self.assertNotEqual(limits.network_prefix("192.0.2.7"), limits.network_prefix("192.0.3.7"))
        self.assertEqual(limits.network_prefix("2001:db8:1:2::1"), limits.network_prefix("2001:db8:1:3::1"))
        self.assertNotEqual(limits.network_prefix("2001:db8:1::1"), limits.network_prefix("2001:db8:2::1"))
        self.assertEqual(limits.network_prefix("::ffff:192.0.2.1"), "192.0.2.0/24")
        self.assertEqual(limits.network_prefix("rubbish"), "unknown")

    def test_what_was_seen(self):
        seen = limits.Recent(100, 2)
        a, b, c = (1, "a"), (2, "b"), (2, "c")
        seen.add(a, 0.0)
        self.assertTrue(seen.has(a, 99.0))
        self.assertFalse(seen.has(a, 100.0))
        seen.add(b, 1.0)
        seen.add(c, 2.0)
        self.assertFalse(seen.has(a, 3.0))
        seen.add(a, 4.0)
        seen.forget(2)
        self.assertEqual([seen.has(k, 5.0) for k in (a, c)], [True, False])

    def test_the_owner_ends_the_delay(self):
        for _ in range(6):
            self.wrong(100.0)
        self.assertGreater(self.wrong(100.0), 0)
        flying = self.slow.enter(1, True, "b", 100.0)[0]   # another network: free
        self.slow.forgive(1)
        self.slow.forgive(7)   # an account nobody guessed at
        # The shared delay starts over, with the try in flight still counted; network "a" has had its free ones.
        self.assertEqual([self.wrong(100.0) for _ in range(4)], [0] * 4)
        self.assertGreater(self.wrong(100.0), 0)
        flying.release()


if __name__ == "__main__":
    unittest.main()
