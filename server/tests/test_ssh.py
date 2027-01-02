# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""SSH without passwords (msbsetup.ssh): only with a key that is proven to work, else nothing changes."""
import os
import unittest
from unittest import mock

from msbsetup import common, maintain, ssh
from tests import fakerun

HOME = "/home/dom"
KEYS = HOME + "/.ssh/authorized_keys"
OTHER_PRINT = "SHA256:" + "A" * 43


class Harden(unittest.TestCase):
    def setUp(self):
        self.installed = fakerun.Installed(self)
        self.machine = self.installed.machine
        self.machine.users.add("dom")
        self.make_key()
        self.sign_in(self.print)

    def make_key(self):
        key = os.path.join(self.installed.folder, "id")
        common.Runner().check(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", key])
        with open(key + ".pub") as f:
            self.machine.put(KEYS, f.read())
        os.chmod(self.machine.path(HOME), 0o755)
        os.chmod(self.machine.path(HOME + "/.ssh"), 0o700)
        os.chmod(self.machine.path(KEYS), 0o600)
        self.print = common.Runner().check(["ssh-keygen", "-l", "-f", key + ".pub"]).out.split()[1]

    def sign_in(self, fingerprint, address=fakerun.PERSON, port=50000):
        self.machine.journal += "Accepted publickey for dom from %s port %d ssh2: ED25519 %s\n" % (address, port,
                                                                                                  fingerprint)

    def harden(self, from_value=""):
        self.ctx = self.installed.run()
        self.machine.calls.clear()
        return ssh.harden(self.ctx, "dom", from_value)

    def refused(self, part, from_value=""):
        self.assertFalse(self.harden(from_value))
        self.assertIn(part, self.ctx.io.text())
        self.assertFalse(os.path.exists(self.machine.path(ssh.DROPIN)))
        self.assertEqual(self.machine.ran("systemctl"), [])

    def test_on_with_a_proven_key(self):
        for from_value in ("", fakerun.FROM):
            with self.subTest(from_value=from_value):
                common.remove_file(self.machine.root, ssh.DROPIN)
                self.assertTrue(self.harden(from_value))
                self.assertEqual(self.machine.get(ssh.DROPIN), ssh.TEXT)
                self.assertIn("other users who signed in with a password now need a key", self.ctx.io.text())
                argvs = [list(argv) for argv, _, _ in self.machine.calls]
                self.assertLess(argvs.index(["sshd", "-t"]),
                                argvs.index(["systemctl", "try-reload-or-restart", "ssh"]))
                self.assertTrue(common.Manifest(self.machine.path(common.MANIFEST)).has("sshd", ssh.DROPIN))

    def test_a_second_run_changes_nothing(self):
        self.assertTrue(self.harden())
        self.machine.journal = ""
        self.assertTrue(self.harden())
        self.assertEqual(self.machine.effects(), [])

    def test_no_key_file(self):
        common.remove_file(self.machine.root, KEYS)
        self.refused("no authorized SSH key")

    def test_empty_key_file(self):
        self.machine.put(KEYS, "")
        self.refused("no authorized SSH key")

    def test_a_key_file_others_can_write(self):
        os.chmod(self.machine.path(KEYS), 0o622)
        self.refused("written by others")

    def test_no_sign_in_in_the_journal(self):
        self.machine.journal = ""
        self.refused("no sign-in")

    def test_the_key_of_the_sign_in_is_gone(self):
        self.machine.journal = ""
        self.sign_in(OTHER_PRINT)
        self.refused("no sign-in")

    def test_without_ssh_connection_the_address_is_the_journals(self):
        self.machine.journal = ""
        self.sign_in(self.print, "203.0.113.5")
        self.assertTrue(self.harden())
        self.assertIn(["sshd", "-T", "-C", "user=dom,host=localhost,addr=203.0.113.5"], self.machine.ran("sshd"))
        self.assertIn("--since", self.machine.ran("journalctl")[0])

    def test_with_from_only_that_connection_counts(self):
        self.machine.journal = ""
        self.sign_in(self.print, port=40000)
        self.refused("from this connection", fakerun.FROM)
        self.refused("no established SSH connection", "203.0.113.9 1 192.0.2.10 22")

    def test_keys_not_accepted_or_not_enough(self):
        self.machine.sshd_effective["pubkeyauthentication"] = "no"
        self.refused("does not accept keys")
        self.machine.sshd_effective.update(pubkeyauthentication="yes", authenticationmethods="publickey,password")
        self.refused("more than a key")

    def test_sshd_refuses_the_file(self):
        self.machine.fail[("sshd", "-t")] = common.Result(255, "", "bad line")
        self.refused("bad line")

    def test_an_earlier_line_wins(self):
        self.machine.sshd_earlier["passwordauthentication"] = "yes"
        self.refused("is read first")

    def test_a_reload_that_fails_takes_the_file_back(self):
        self.machine.fail[("systemctl", "try-reload-or-restart")] = common.Result(1, "", "no")
        self.assertFalse(self.harden())
        self.assertFalse(os.path.exists(self.machine.path(ssh.DROPIN)))

    def test_a_file_of_that_name_not_ours(self):
        self.machine.put(ssh.DROPIN, "PasswordAuthentication yes\n")
        self.assertFalse(self.harden())
        self.assertEqual(self.machine.get(ssh.DROPIN), "PasswordAuthentication yes\n")

    def test_the_file_an_uninstall_left_is_taken_over(self):
        self.machine.put(ssh.DROPIN, ssh.TEXT)
        self.assertTrue(self.harden())
        self.assertIn("SSH already takes keys only", self.ctx.io.text())
        self.assertTrue(common.Manifest(self.machine.path(common.MANIFEST)).has("sshd", ssh.DROPIN))

    def test_it_does_not_speak_for_every_user(self):
        self.assertTrue(self.harden())
        self.assertNotIn("every user", self.ctx.io.text())
        self.assertIn("Match block", self.ctx.io.text())

    def test_the_person_is_the_one_behind_sudo(self):
        with mock.patch.dict(os.environ, {"SUDO_USER": "dom"}):
            self.assertEqual(ssh.login_user(), "dom")
        with mock.patch.dict(os.environ, {}, clear=True):
            self.assertEqual(ssh.login_user(), "root")

    def test_uninstall_leaves_it_and_says_so(self):
        self.assertTrue(self.harden())
        ctx = self.installed.run({"Uninstall": "y", "Write a last backup": "", "Delete the dongle key": "",
                                  "Delete the website": "y", "Delete the backups": ""})
        maintain.uninstall(ctx)
        self.assertEqual(self.machine.get(ssh.DROPIN), ssh.TEXT)
        self.assertIn("SSH still takes keys only", ctx.io.text())


if __name__ == "__main__":
    unittest.main()
