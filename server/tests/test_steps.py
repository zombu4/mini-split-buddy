# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Apply and resume (design 10.4, 10.5), against the fake machine."""
import asyncio
import importlib
import json
import os
import shutil
import sys
import tarfile
import tempfile
import types
import unittest
from unittest import mock

from msbsetup import checks, common, program, questions, steps
from tests import fakerun


class StepsTest(unittest.TestCase):
    def setUp(self):
        self.machine = fakerun.FakeMachine()
        self.addCleanup(self.machine.close)
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        self.package = fakerun.package(self.folder.name)
        self.cert, self.key = fakerun.make_pair(self.folder.name)
        self.broker = fakerun.FakeMosquitto()
        self.machine.quiet_nginx()
        # What listens once everything is installed.
        self.machine.listening += ["tcp LISTEN 0 511 0.0.0.0:8883 0.0.0.0:*", "tcp LISTEN 0 511 0.0.0.0:8884 0.0.0.0:*"]

    def answers(self, **changes):
        changes.setdefault("cert_pem", self.cert)
        changes.setdefault("key_pem", self.key)
        return fakerun.answers(**changes)

    def install(self, answers=None):
        answers = answers or common.load_answers(self.machine.root)
        return steps.run(answers, self.machine, root=self.machine.root, package=self.package,
                         broker_setup=self.broker)

    def position(self, *start):
        for number, (argv, _, _) in enumerate(self.machine.calls):
            if argv[:len(start)] == start:
                return number
        self.fail("never ran: %s" % " ".join(start))

    def env(self):
        return steps.read_env(self.machine.root)

    def manifest(self):
        return common.Manifest(self.machine.path(common.MANIFEST))

    def test_order_of_commands(self):
        self.install(self.answers())
        first_listener = [n for n, (argv, _, _) in enumerate(self.machine.calls)
                          if argv[:2] == ("apt-get", "install") and "mosquitto" in argv][0]
        self.assertLess(self.position("ufw", "reload"), first_listener)
        opened = self.position("ufw", "allow", "8883/tcp")
        self.assertGreater(opened, first_listener)
        self.assertGreater(opened, self.position("systemctl", "restart", "nginx"))

    def test_owner_shaped_server(self):
        before = list(self.machine.rules)
        self.install(self.answers())
        self.assertEqual(self.machine.rules, before + ["ufw allow 8883/tcp", "ufw allow 8884/tcp"])
        self.assertEqual(self.machine.ran("ufw", "delete"), [])
        # nginx.conf reads these folders no more: their files go into an archive beside the backups and are removed.
        held = set()
        backups = self.machine.path(common.BACKUP_DIR)
        for name in os.listdir(backups):
            if name.startswith("nginx-leftovers-"):
                with tarfile.open(os.path.join(backups, name)) as archive:
                    held |= set(archive.getnames())
        for name in ("/etc/nginx/conf.d/00-quiet.conf", "/etc/nginx/sites-enabled/holding"):
            self.assertFalse(os.path.lexists(self.machine.path(name)), name)
            self.assertIn(name.lstrip("/"), held)
        self.assertTrue(os.path.exists(self.machine.path("/var/www/holding/e.html")))
        self.assertEqual(self.machine.get(common.NGINX_CONF + ".dist"), fakerun.fixture("nginx-main.conf"))
        self.assertEqual(self.machine.get(common.ERROR_FILE), "example reply")

    def test_manifest_entry_comes_before_the_effect(self):
        real = self.machine.run

        def checked(argv, input=None, env=None):
            if list(argv[:2]) == ["ufw", "allow"]:
                self.assertTrue(self.manifest().has("rule", list(argv)), argv)
            if argv[0] == "useradd":
                self.assertTrue(self.manifest().has("user", "msbweb"))
            return real(argv, input=input, env=env)

        self.machine.run = checked
        self.install(self.answers())

    def test_install_conf_holds_no_secret(self):
        spare = fakerun.public_line(self.folder.name)
        mail = {"host": "smtp.example.org", "port": 587, "security": "starttls", "user": "me", "password": "mail-secret",
                "sender": "gw@example.org"}
        self.install(self.answers(mail=mail, spare_key=spare))
        text = self.machine.get(common.INSTALL_CONF)
        for secret in ("correct horse battery", "mail-secret", "$argon2id$", "PRIVATE KEY"):
            self.assertNotIn(secret, text)
        self.assertEqual(self.env()["MAIL_PASSWORD"], "mail-secret")
        for name in (common.INSTALL_CONF, common.MANIFEST, common.WEB_KEY):
            self.assertEqual(os.stat(self.machine.path(name)).st_mode & 0o077, 0, name)

    def test_password_reaches_only_the_hashing_program(self):
        self.install(self.answers())
        for argv, stdin, _ in self.machine.calls:
            self.assertNotIn("correct horse battery", " ".join(argv))
            if argv[0] != "python3":
                self.assertNotIn("correct horse battery", stdin or "")

    def test_certificate_files_are_written_at_step_1(self):
        self.machine.fail[("ufw", "reload")] = common.Result(1, "", "broken")
        with self.assertRaises(common.Stop):
            self.install(self.answers())
        self.assertEqual(self.machine.get(common.WEB_CRT), self.cert)
        self.assertEqual(self.machine.get(common.WEB_KEY), self.key)
        self.assertEqual(steps.resume_point(self.manifest()), 2)
        self.assertEqual(self.machine.get(common.BEFORE_RULES), fakerun.fixture("before.rules"))

    def test_second_run_changes_nothing(self):
        self.install(self.answers())
        before = self.machine.tree()
        self.machine.calls.clear()
        self.install()
        self.assertEqual(self.machine.tree(), before)
        self.assertEqual(self.machine.effects(), [])

    def resume_after(self, key, step):
        self.machine.fail[key] = common.Result(1, "", "cut")
        with self.assertRaises(common.Stop):
            self.install(self.answers())
        self.assertEqual(steps.resume_point(self.manifest()), step)
        del self.machine.fail[key]
        answers = common.load_answers(self.machine.root)
        self.assertEqual(answers.admin_password, "")
        self.install(answers)
        self.assertEqual(steps.resume_point(self.manifest()), len(steps.STEPS) + 1)
        self.assertEqual(self.machine.admins, 1)

    def test_resume_at_step_3_before_the_account(self):
        self.resume_after(("useradd",), 3)

    def test_resume_at_step_6(self):
        self.resume_after(("nginx", "-t"), 6)

    def test_failed_nginx_test_restores_the_previous_file(self):
        self.machine.fail[("nginx", "-t")] = common.Result(1, "", "bad")
        with self.assertRaisesRegex(common.Stop, "previous one is back"):
            self.install(self.answers())
        self.assertEqual(self.machine.get(common.NGINX_CONF), fakerun.fixture("nginx-main.conf"))

    def test_broker_files_are_added_to_its_apparmor_profile(self):
        # Ubuntu ships this profile; without the local lines mosquitto cannot read its certificate or dynsec file.
        self.machine.put(common.MOSQUITTO_APPARMOR, "profile mosquitto /usr/sbin/mosquitto {\n}\n")
        self.install(self.answers())
        with open(self.machine.path(common.MOSQUITTO_APPARMOR_LOCAL)) as f:
            text = f.read()
        self.assertIn("/etc/mosquitto/msb/* r,", text)
        self.assertIn("/var/lib/mosquitto/dynamic-security.json rw,", text)
        self.assertLess(self.position("apparmor_parser", "-r", common.MOSQUITTO_APPARMOR),
                        self.position("systemctl", "restart", "mosquitto"))
        self.assertTrue(self.manifest().has("file", common.MOSQUITTO_APPARMOR_LOCAL))

    def test_without_the_profile_nothing_is_added(self):
        self.install(self.answers())
        self.assertFalse(os.path.exists(self.machine.path(common.MOSQUITTO_APPARMOR_LOCAL)))
        self.assertEqual(self.machine.ran("apparmor_parser"), [])

    def test_dongle_certificate(self):
        self.install(self.answers())
        text = common.Runner().check(["openssl", "x509", "-in", self.machine.path(common.DONGLE_CRT), "-noout",
                                      "-subject", "-ext", "subjectAltName"]).out
        self.assertIn("IP Address:127.0.0.1", text)
        self.assertEqual(text.splitlines()[0].replace("subject=", "").strip(), "")

    def test_connection_line_byte_for_byte(self):
        pem = "-----BEGIN PUBLIC KEY-----\nAAAA\nBBBB\n-----END PUBLIC KEY-----\n"
        a = fakerun.answers()
        self.assertEqual(steps.connection_line(a, pem), "msb1;dongle.example.org;8883;8884;AAAABBBB")
        a.spare_key = "CCCC"
        self.assertEqual(steps.connection_line(a, pem), "msb1;dongle.example.org;8883;8884;AAAABBBB;CCCC")
        a.spare_key = "C" * 400
        with self.assertRaises(common.Stop):
            steps.connection_line(a, pem)

    def test_web_env(self):
        self.install(self.answers())
        env = self.env()
        self.assertEqual((env["WEB_NAME"], env["REPLY_TEXT"]), ("web.example.org", "example reply"))
        self.assertTrue(env["DB_PASSWORD"] and env["BROKER_PASSWORD"])
        self.assertTrue(env["CONNECTION_LINE"].startswith("msb1;dongle.example.org;8883;8884;"))

    def test_ssh_limit_is_last(self):
        self.install(self.answers(ssh_sources=["192.0.2.0/24"]))
        last = [argv for argv, _, _ in self.machine.calls][-1]
        self.assertEqual(last[0], "/usr/local/sbin/msb-ssh-limit")
        self.assertEqual(list(last[1:]), ["--from", fakerun.FROM, "192.0.2.0/24"])

    def test_sshd_configuration_is_not_touched(self):
        self.machine.put("/etc/ssh/sshd_config", "PasswordAuthentication yes\n")
        self.install(self.answers(ssh_sources=["192.0.2.0/24"]))
        self.assertEqual(self.machine.get("/etc/ssh/sshd_config"), "PasswordAuthentication yes\n")
        for argv, _, _ in self.machine.calls:
            self.assertNotIn("sshd_config", " ".join(argv))
            if argv[0] == "sshd":
                self.assertEqual(list(argv), ["sshd", "-T"])

    def test_programs_and_timers(self):
        self.install(self.answers())
        for name in common.PROGRAMS_ALWAYS + common.PROGRAMS_PASTED_CERT + common.PROGRAMS_PROXIED:
            self.assertEqual(os.readlink(self.machine.path(common.SBIN + "/" + name)),
                             common.CURRENT + "/setup/" + name)
        self.assertEqual(os.readlink(self.machine.path(common.CURRENT)), common.OPT_DIR + "/1.0.0")
        self.assertTrue(self.machine.ran("systemctl", "enable", "--now", "msb-ranges.timer"))


class RunScreenTest(unittest.TestCase):
    """What the person sees, and what a second start of the installer does."""
    setUp = StepsTest.setUp
    answers = StepsTest.answers
    manifest = StepsTest.manifest

    def steps_run(self, io):
        # As the confirmed summary leaves them: the firewall lines the person said yes to.
        confirmed = ["ufw allow 8883/tcp", "ufw allow 8884/tcp"]
        return steps.run(self.answers(firewall_approved=confirmed), self.machine, root=self.machine.root, package=self.package, io=io,
                         broker_setup=self.broker)

    def again(self, answers, *argv):
        """The installer started again, as the person does it."""
        io = fakerun.FakeIO(answers)
        with mock.patch.object(steps, "time"):
            program.install(list(argv), self.package, runner=self.machine, root=self.machine.root, io=io,
                            broker_setup=self.broker)
        return io

    def cut(self, *command):
        """An install that fails where `command` runs; returns the message."""
        self.machine.fail[command] = common.Result(1, "", "it broke")
        with self.assertRaises(common.Stop) as stopped:
            self.steps_run(fakerun.FakeIO())
        del self.machine.fail[command]
        return str(stopped.exception)

    def test_progress_lines(self):
        with mock.patch.object(steps, "time"):
            io = fakerun.FakeIO()
            self.steps_run(io)
        for number, name in enumerate(steps.STEP_NAMES, 1):
            self.assertIn("[%d/10] %s" % (number, name), io.said)
        self.assertEqual(io.said.count("done"), 10)

    def test_a_failed_step_says_what_where_and_what_next(self):
        message = self.cut("systemctl", "restart", "mosquitto")
        for said in ("step 4 of 10", "it broke", "journalctl -u mosquitto", "Run the same command again",
                     "asks nothing again"):
            self.assertIn(said, message)

    def test_a_failure_without_a_service_names_no_log(self):
        message = self.cut("useradd")
        self.assertIn("it broke", message)
        self.assertNotIn("journalctl", message)

    def test_a_failure_before_step_1_keeps_the_draft(self):
        common.write_file(self.machine.root, common.DRAFT, "{}", 0o600)
        message = self.cut("apt-get", "update")
        self.assertIn("only the password", message)
        self.assertTrue(os.path.exists(self.machine.path(common.DRAFT)))
        self.steps_run(None)
        self.assertFalse(os.path.exists(self.machine.path(common.DRAFT)))

    def test_end_screen_and_the_visit(self):
        value = "ab" * 16
        self.machine.put("/run/msb-web/setup-check", value + "\n")
        io = fakerun.FakeIO()
        with mock.patch.object(steps.secrets, "token_hex", side_effect=lambda n: value if n == 16 else "cd" * n):
            self.steps_run(io)
        text = io.text()
        for said in ("Installed.", "Your website   https://web.example.org", "Sign in as     boss",
                     'press "Add a dongle"', "sudo msb-mail", "sudo msb-backup",
                     "sudo msb-newkey --spare '<line>'", 'sudo msb-ssh-limit --from "$SSH_CONNECTION"',
                     "sudo msb-upgrade", "sudo msb-uninstall", "sudo msb-ranges",
                     "https://web.example.org/setup-check/" + value, "Your visit arrived."):
            self.assertIn(said, text)
        self.assertNotIn("msb1;", text)   # one paste: the website's line carries the server, not the end screen

    def test_end_screen_without_a_visit_waits_for_enter(self):
        io = fakerun.FakeIO()
        with mock.patch.object(steps, "time") as clock:
            self.steps_run(io)
        self.assertEqual(clock.sleep.call_count, 600)
        self.assertIn("No visit arrived yet. Check the Cloudflare SSL mode (Full or Full (strict))", io.text())
        self.assertTrue(self.manifest().has("state", "finished"))

    def test_the_check_address_leads_to_the_sign_in_page(self):
        # The web app's database, broker and hashing libraries are not needed for this one handler; where the test
        # machine lacks them, stand-ins let the module load.
        missing = {}
        for name in ("aiomysql", "argon2", "argon2.exceptions", "paho", "paho.mqtt", "paho.mqtt.client"):
            try:
                importlib.import_module(name)
            except ImportError:
                missing[name] = mock.MagicMock()
        with mock.patch.dict(sys.modules, missing):
            api = importlib.import_module("msbweb.api")
        seen = self.machine.path("/seen")
        request = types.SimpleNamespace(
            match_info={"random": "ab" * 16},
            app={api.APP: types.SimpleNamespace(settings=types.SimpleNamespace(setup_check=seen))})
        answer = asyncio.run(api.get_setup_check(request))
        self.assertEqual((answer.status, answer.headers["Location"]), (302, "/"))
        self.assertEqual(self.machine.get("/seen"), "ab" * 16 + "\n")

    def test_a_rerun_shows_the_summary_and_asks_nothing_else(self):
        self.cut("nginx", "-t")
        self.machine.calls.clear()
        io = self.again({"Enter to go on": ""})
        self.assertEqual(len(io.asked), 1)
        self.assertIn("Going on from step 6 of 10.", io.text())
        self.assertIn("https://web.example.org", io.text())
        self.assertEqual(self.machine.ran("resolvectl"), [])          # the names are not looked up again
        self.assertTrue(self.manifest().has("state", "finished"))

    def test_an_install_cut_by_the_earlier_installer_goes_on(self):
        self.cut("nginx", "-t")
        conf = common.InstallConf.load(self.machine.path(common.INSTALL_CONF))
        del conf.values["cert_from"]                                  # a key that installer did not write
        conf.save()
        self.assertEqual(len(self.again({"Enter to go on": ""}).asked), 1)

    def test_answers_of_steps_that_ran_cannot_be_changed(self):
        self.cut("nginx", "-t")
        io = self.again({"Enter to go on": ["1", "2", "3", "5", ""]})
        self.assertEqual(io.text().count("already done; uninstall"), 4)
        self.assertIn("sudo apt-get purge mosquitto", io.text())

    def test_the_certificate_can_be_changed_before_step_6(self):
        self.cut("nginx", "-t")
        cert, key = fakerun.make_pair(self.folder.name)
        self.again({"Enter to go on": ["4", ""], "Keep using it?": "n", "Paste the certificate": cert,
                    "Paste the private key": key})
        self.assertEqual(self.machine.get(common.WEB_CRT), cert)

    def test_the_sign_in_can_be_changed_before_the_account_exists(self):
        self.cut("useradd")
        io = self.again({"Enter to go on": ["5", ""], "User name": "chief", "E-mail address": "",
                         "Password": "another long password", "The same again": "another long password"})
        self.assertIn("Sign in as     chief", io.text())
        self.assertTrue(any("'chief'" in sql for sql in self.machine.sql))
        self.assertNotIn("another long password", self.machine.get(common.INSTALL_CONF))

    def test_an_option_that_differs_is_refused(self):
        self.cut("nginx", "-t")
        for argv in (["--ports", "9001,9002"], ["--server-name", "other"]):
            with self.assertRaisesRegex(common.Stop, "already installed with"):
                self.again({}, *argv)
        self.again({"Enter to go on": ""}, "--ports", "8883,8884", "--server-name", "example reply")

    def test_a_taken_dongle_port_stops_the_install_with_the_ports_option(self):
        self.machine.listening = [line for line in self.machine.listening if ":888" not in line]
        self.machine.listening.append("tcp LISTEN 0 511 127.0.0.1:8883 0.0.0.0:*")
        io = fakerun.FakeIO()
        with self.assertRaisesRegex(common.Stop, "not clean enough"):
            program.install([], self.package, runner=self.machine, root=self.machine.root, io=io,
                            broker_setup=self.broker)
        self.assertIn("run again with --ports <broker>,<sign-up>", io.text())
        self.assertEqual((io.asked, self.machine.effects()), ([], []))
        # With the dongles moved, the same listener stops nothing: the first question is reached.
        with mock.patch.object(questions, "ask", side_effect=common.Stop("asked")) as asked:
            with self.assertRaisesRegex(common.Stop, "asked"):
                program.install(["--ports", "9883,9884"], self.package, runner=self.machine, root=self.machine.root,
                                io=fakerun.FakeIO(), broker_setup=self.broker)
        self.assertEqual(asked.call_args.kwargs["options"].ports, (9883, 9884))

    def test_uninstall_of_an_unfinished_install(self):
        self.cut("nginx", "-t")
        io = self.again({"Uninstall": "y", "Delete the dongle key": "y", "Delete the website": "y"}, "--uninstall")
        self.assertFalse(os.path.exists(self.machine.path(common.CONF_DIR)))
        self.assertIn("sudo apt-get purge mosquitto && sudo rm -r /etc/mosquitto", io.text())
        # After that advice the server is clean enough to install on again.
        self.machine.packages.discard("mosquitto")
        self.machine.databases = ["information_schema", "mysql", "performance_schema", "sys"]
        self.machine.listening = [line for line in self.machine.listening if ":888" not in line]
        shutil.rmtree(self.machine.path(common.MOSQUITTO_DIR), ignore_errors=True)
        self.assertEqual(checks.clean_server(self.machine, self.machine.root), [])

    def test_uninstall_right_after_step_1_asks_no_database(self):
        self.cut("ufw", "reload")
        self.machine.refuse_root_login = True
        self.again({"Uninstall": "y", "Delete the website": "y"}, "--uninstall")
        self.assertFalse(os.path.exists(self.machine.path(common.CONF_DIR)))


class ManifestTest(unittest.TestCase):
    def test_record_reload_and_forget(self):
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "manifest")
            manifest = common.Manifest(path)
            manifest.record("rule", ["ufw", "allow", "1/tcp"])
            manifest.record("step", 1)
            manifest.record("step", 1)
            with open(path, "a") as f:
                f.write(json.dumps(["step", 2]))          # a half written last line
            again = common.Manifest(path)
            self.assertEqual(again.values("step"), [1])
            again.forget("rule", ["ufw", "allow", "1/tcp"])
            self.assertEqual(common.Manifest(path).values("rule"), [])


if __name__ == "__main__":
    unittest.main()
