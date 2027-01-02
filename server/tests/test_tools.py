# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The maintenance programs (design 4.3, 4.4, 7.3, 10.4)."""
import os
import smtplib
import unittest

from msbsetup import common, maintain, steps
from msbweb import notices
from tests import fakerun

MAIL = {"host": "smtp.example.org", "port": 587, "security": "starttls", "user": "me", "password": "old",
        "sender": "gw@example.org"}
MAIL_ANSWERS = {"SMTP host": "smtp2.example.org", "SMTP port": "465", "STARTTLS": "tls", "SMTP user": "you",
                "SMTP password": "new", "Sender": "gw@example.org", "Send a test": "me@example.org"}


class Base(unittest.TestCase):
    changes = {}

    def setUp(self):
        self.installed = fakerun.Installed(self, **self.changes)
        self.machine = self.installed.machine

    def env(self):
        return steps.read_env(self.machine.root)

    def noticed(self):
        return [n["id"] for n in notices.read(self.machine.path(common.NOTICES))]


class MailTest(Base):
    changes = {"mail": MAIL}

    def test_kept_only_on_yes(self):
        ctx = self.installed.run(dict(MAIL_ANSWERS, **{"Did it arrive": "y"}))
        self.assertTrue(maintain.set_mail(ctx, send=lambda account, to: None))
        self.assertEqual((self.env()["MAIL_HOST"], self.env()["MAIL_SECURITY"]), ("smtp2.example.org", "tls"))
        self.assertTrue(self.machine.ran("systemctl", "restart", "msb-web"))

    def test_existing_account_stays_on_failure(self):
        def send(account, to):
            raise smtplib.SMTPException("no")
        ctx = self.installed.run(dict(MAIL_ANSWERS))
        self.assertFalse(maintain.set_mail(ctx, send=send))
        self.assertEqual(self.env()["MAIL_PASSWORD"], "old")
        self.assertEqual(self.machine.effects(), [])

    def test_off(self):
        maintain.set_mail(self.installed.run(), off=True)
        self.assertFalse([k for k in self.env() if k.startswith("MAIL_")])


class KeyTest(Base):
    def key_file(self, name="new.pem", curve="P-256"):
        path = os.path.join(self.installed.folder, name)
        common.Runner().check(["openssl", "genpkey", "-algorithm", "EC", "-pkeyopt", "ec_paramgen_curve:" + curve,
                               "-out", path])
        return path

    def as_spare(self, path):
        """The key's public line becomes the spare that dongles are given: only such a key is installed."""
        public = common.Runner().check(["openssl", "pkey", "-in", path, "-pubout"]).out
        maintain.set_spare(self.installed.run(), "".join(public.split("\n")[1:-2]))
        return path

    def main_line(self):
        return self.env()["CONNECTION_LINE"].split(";")[4]

    def test_spare_refuses_the_main_key_and_other_things(self):
        ctx = self.installed.run()
        before = self.env()["CONNECTION_LINE"]
        for line in (self.main_line(), "AAAA"):
            with self.assertRaises(common.Stop):
                maintain.set_spare(ctx, line)
        self.assertEqual(self.env()["CONNECTION_LINE"], before)

    def test_new_spare_says_earlier_dongles_need_the_new_line(self):
        ctx = self.installed.run()
        maintain.set_spare(ctx, fakerun.public_line(self.installed.folder))
        text = ctx.io.text()
        self.assertLess(text.index("Connection line:"), text.index("Dongles added before"))
        self.assertIn("Add each of them again", text)
        self.assertIn("paste the new line", text)

    def test_install_with_a_new_spare_says_the_same(self):
        path = self.as_spare(self.key_file())
        ctx = self.installed.run()
        maintain.install_key(ctx, path, fakerun.public_line(self.installed.folder))
        self.assertIn("Dongles added before", ctx.io.text())

    def test_new_spare(self):
        line = fakerun.public_line(self.installed.folder)
        maintain.set_spare(self.installed.run(), line)
        self.assertTrue(self.env()["CONNECTION_LINE"].endswith(";" + line))
        self.assertEqual(common.InstallConf.load(self.machine.path(common.INSTALL_CONF)).values["spare_key"], line)

    def test_install_refuses_another_curve(self):
        old = self.machine.get(common.DONGLE_KEY)
        with self.assertRaises(common.Stop):
            maintain.install_key(self.installed.run(), self.key_file(curve="P-384"))
        self.assertEqual(self.machine.get(common.DONGLE_KEY), old)

    def test_install_keeps_the_old_pair_aside(self):
        old_key, old_line = self.machine.get(common.DONGLE_KEY), self.main_line()
        path = self.as_spare(self.key_file())
        ctx = self.installed.run()
        maintain.install_key(ctx, path)
        self.assertEqual(self.machine.get(common.DONGLE_KEY + maintain.ASIDE_SUFFIX), old_key)
        self.assertNotEqual(self.main_line(), old_line)
        self.assertIn("No spare key is left", ctx.io.text())
        self.assertTrue(self.machine.ran("systemctl", "restart", "msb-web"))


class CertificateTest(Base):
    def test_notice_under_30_days_and_cleared_after(self):
        key = ("openssl", "x509", "-noout", "-checkend")
        self.machine.fail[key] = common.Result(1, "", "")
        maintain.check_certificate(self.installed.run(), send=lambda *a: None)
        self.assertEqual(self.noticed(), ["certificate"])
        del self.machine.fail[key]
        maintain.check_certificate(self.installed.run(), send=lambda *a: None)
        self.assertEqual(self.noticed(), [])

    def test_new_pair(self):
        cert, key = fakerun.make_pair(self.installed.folder)
        ctx = self.installed.run({"Paste the certificate": cert, "Paste the private key": key})
        maintain.replace_certificate(ctx)
        self.assertEqual(self.machine.get(common.WEB_CRT), cert)
        self.assertTrue(self.machine.ran("systemctl", "reload", "nginx"))


class RangesTest(Base):
    def change(self):
        # 203.0.113.0/24 is gone, 192.0.2.128/25 is new.
        self.machine.ranges = ("198.51.100.0/24\n192.0.2.128/25\n", fakerun.RANGES6)

    def test_only_a_notice_without_apply(self):
        self.change()
        rules = list(self.machine.rules)
        saved = self.machine.get(common.PROXY_RANGES)
        maintain.check_ranges(self.installed.run(), send=lambda *a: None)
        self.assertEqual(self.noticed(), ["proxy-ranges"])
        self.assertEqual((self.machine.rules, self.machine.get(common.PROXY_RANGES)), (rules, saved))

    def test_apply_adds_before_deleting_and_shows_first(self):
        self.change()
        # An allow of a gone range that the installer neither made nor adopted stays.
        self.machine.rules.append("ufw allow from 203.0.113.0/24 to any port 443 proto tcp")
        ctx = self.installed.run({"Apply these changes": "y"})
        maintain.check_ranges(ctx, apply=True, send=lambda *a: None)
        made = self.machine.ran("ufw", "allow")
        gone = self.machine.ran("ufw", "delete")
        self.assertEqual([c[3] for c in made], ["192.0.2.128/25"])
        self.assertEqual(gone, [["ufw", "delete", "allow", "from", "203.0.113.0/24", "to", "any", "port", "80,443",
                                 "proto", "tcp"]])
        order = [argv[:2] for argv, _, _ in self.machine.calls if argv[:1] == ("ufw",) and argv[1] in ("allow", "delete")]
        self.assertEqual(order, [("ufw", "allow"), ("ufw", "delete")])
        self.assertIn("ufw delete allow from 203.0.113.0/24", ctx.io.text())
        self.assertIn("192.0.2.128/25 1;", self.machine.get(common.PROXY_GEO))

    def test_no_changes_nothing(self):
        self.change()
        ctx = self.installed.run({"Apply these changes": ""})
        maintain.check_ranges(ctx, apply=True, send=lambda *a: None)
        self.assertEqual(self.machine.effects(), [])


class SshLimitTest(Base):
    def test_nothing_without_a_matching_peer(self):
        with self.assertRaises(common.Stop):
            maintain.limit_ssh(self.installed.run(), "203.0.113.9 1 2 22", ["203.0.113.0/24"])
        with self.assertRaises(common.Stop):
            maintain.limit_ssh(self.installed.run(), fakerun.FROM, ["203.0.113.0/24"])
        self.assertEqual(self.machine.effects(), [])

    def test_deletes_only_allows_from_anywhere(self):
        self.machine.rules.append("ufw allow 22/tcp")
        maintain.limit_ssh(self.installed.run(), fakerun.FROM, [fakerun.PERSON])
        self.assertEqual(self.machine.ran("ufw", "delete"), [["ufw", "delete", "allow", "22/tcp"]])
        self.assertIn("ufw allow from 192.0.2.0/24 to any port 22 proto tcp comment 'ssh range'", self.machine.rules)


if __name__ == "__main__":
    unittest.main()
