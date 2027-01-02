# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Upgrade, backup, restore and uninstall (design 10.5)."""
import os
import shutil
import tarfile
import time
import unittest
from unittest import mock

from msbsetup import backup, common, leftovers, maintain, program, steps, upgrade
from tests import fakerun


class Base(unittest.TestCase):
    def setUp(self):
        self.installed = fakerun.Installed(self)
        self.machine = self.installed.machine


class UpgradeTest(Base):
    def apply(self, ctx, confirm_file=lambda name: False, confirm_rule=lambda text: False):
        upgrade.apply(ctx, "1.1.0", "1.0.0", confirm_file, confirm_rule,
                      make_backup=lambda: backup.make(ctx.runner, ctx.root),
                      restore_database=lambda archive: backup.load_dump(ctx, archive))

    def new_run(self, schema=None):
        folder = fakerun.package(self.installed.folder, "1.1.0")
        if schema:
            newest = max(int(n.partition(".")[0]) for n in os.listdir(os.path.join(folder, "schema")))
            with open(os.path.join(folder, "schema", "%03d.sql" % (newest + 1)), "w") as f:
                f.write(schema)
        target = self.machine.path(common.OPT_DIR + "/1.1.0")
        shutil.copytree(folder, target)
        self.installed.package = target
        return self.installed.run()

    def current(self):
        return os.readlink(self.machine.path(common.CURRENT))

    def test_upgrade_moves_current(self):
        self.apply(self.new_run())
        self.assertEqual(self.current(), common.OPT_DIR + "/1.1.0")

    def test_failing_schema_step_restores_everything(self):
        ctx = self.new_run("BROKEN STATEMENT;\n")
        # The dongle key and the broker's login file among them: without the key no dongle finds the server again.
        before = {n: self.machine.get(n) for n in (common.NGINX_CONF, common.MOSQUITTO_CONF, common.BEFORE_RULES,
                                                   common.WEB_ENV, common.MANIFEST, common.DONGLE_KEY,
                                                   common.DYNSEC)}
        real = self.machine.run

        def run(argv, input=None, env=None):
            if input and input.startswith("BROKEN"):
                return common.Result(1, "", "syntax error")
            return real(argv, input=input, env=env)

        self.machine.run = run
        with self.assertRaisesRegex(common.Stop, "1.0.0 runs again"):
            self.apply(ctx)
        self.assertEqual(self.current(), common.OPT_DIR + "/1.0.0")
        self.assertTrue(any(sql.startswith("-- dump") for sql in self.machine.sql))
        for name, text in before.items():
            self.assertEqual(self.machine.get(name), text, name)
        self.assertFalse(os.path.exists(self.machine.path(common.OPT_DIR + "/1.1.0")))

    def test_a_package_added_by_the_new_version_is_found_and_the_push_key_made_once(self):
        self.machine.packages -= {"python3-cryptography", "tzdata"}
        self.machine.push_keys = 0
        before, sql_before = len(self.machine.calls), len(self.machine.sql)   # the install made a key too
        self.apply(self.new_run())
        ran = [argv for argv, _, _ in self.machine.calls[before:]]
        update = ran.index(("apt-get", "update"))
        install = [n for n, argv in enumerate(ran) if argv[:2] == ("apt-get", "install")][0]
        self.assertLess(update, install)
        made = [sql for sql in self.machine.sql[sql_before:] if "VALUES ('vapid_key'" in sql]
        self.assertEqual((len(made), self.machine.push_keys), (1, 1))
        for argv in ran:
            self.assertNotIn("K" * 43, " ".join(argv))       # never on a command line
        self.apply(self.installed.run())
        self.assertEqual(len([sql for sql in self.machine.sql[sql_before:] if "VALUES ('vapid_key'" in sql]), 1)

    def test_a_restored_database_sends_nothing_that_waited_in_it(self):
        archive = backup.make(self.machine, self.machine.root)
        folder = os.path.join(self.installed.folder, "unpacked")
        os.makedirs(folder)
        backup.unpack(archive, folder, "1.0.0")
        self.machine.sql.clear()
        backup.restore_here(self.installed.run(), folder)
        cleared = [sql for sql in self.machine.sql if "DELETE FROM automation_pending" in sql]
        self.assertEqual(len(cleared), 1)
        self.assertIn("UPDATE automations SET next_due = NULL", cleared[0])

    def test_hand_edited_file_is_asked_before_it_is_replaced(self):
        edited = self.machine.get(common.NGINX_CONF) + "# mine\n"
        self.machine.put(common.NGINX_CONF, edited)
        asked = []
        self.apply(self.new_run(), confirm_file=lambda name: asked.append(name) or False)
        self.assertEqual((asked, self.machine.get(common.NGINX_CONF)), ([common.NGINX_CONF], edited))
        self.apply(self.installed.run(), confirm_file=lambda name: True)
        self.assertNotIn("# mine", self.machine.get(common.NGINX_CONF))
        self.assertEqual(self.machine.get(common.NGINX_CONF + ".msb-edited"), edited)

    def test_new_firewall_opening_is_asked_and_default_no(self):
        self.machine.rules.remove("ufw allow 8884/tcp")
        asked = []
        self.apply(self.new_run(), confirm_rule=lambda text: asked.append(text) or False)
        self.assertEqual(asked, ["ufw allow 8884/tcp"])
        self.assertNotIn("ufw allow 8884/tcp", self.machine.rules)

    def test_new_path_taken_by_another_stops(self):
        ctx = self.new_run()
        ctx.manifest.forget("file", common.MOSQUITTO_DROPIN)
        self.machine.put(common.MOSQUITTO_DROPIN, "somebody else's\n")
        with self.assertRaises(common.Stop):
            self.apply(ctx)
        self.assertEqual(self.machine.get(common.MOSQUITTO_DROPIN), "somebody else's\n")


class BackupTest(Base):
    def test_holds_the_parts_and_is_private(self):
        path = backup.make(self.machine, self.machine.root)
        with tarfile.open(path) as archive:
            names = set(archive.getnames())
        self.assertLessEqual(set(backup.REQUIRED) | {"etc/web.crt", "etc/web.key", "etc/proxy-ranges"}, names)
        self.assertEqual(os.stat(path).st_mode & 0o777, 0o600)
        self.assertEqual(os.stat(os.path.dirname(path)).st_mode & 0o777, 0o700)

    def test_pruned_after_30_days(self):
        old = backup.make(self.machine, self.machine.root, now=time.time() - 40 * 86400)
        os.utime(old, (time.time() - 31 * 86400,) * 2)
        new = backup.make(self.machine, self.machine.root)
        self.assertEqual((os.path.exists(old), os.path.exists(new)), (False, True))


class RestoreTest(Base):
    def setUp(self):
        super().setUp()
        self.machine.put(common.UPDATE_KEY, "the old server's key\n")
        common.Manifest(self.machine.path(common.MANIFEST)).record("marker", "old server")
        self.archive = backup.make(self.machine, self.machine.root)
        self.fresh = fakerun.FakeMachine()
        self.addCleanup(self.fresh.close)
        self.fresh.quiet_nginx()
        # The installer's last check waits for a browser to open its page; no time passes for it here.
        waiting = mock.patch.object(steps, "time")
        waiting.start()
        self.addCleanup(waiting.stop)

    def install(self, argv, package, io):
        return program.install(argv, package, runner=self.fresh, root=self.fresh.root, io=io,
                               broker_setup=fakerun.FakeMosquitto())

    def test_newer_backup_is_refused(self):
        older = fakerun.package(self.installed.folder, "0.9.0")
        with self.assertRaisesRegex(common.Stop, "newer"):
            self.install(["--restore", self.archive], older, fakerun.FakeIO())
        self.assertEqual(self.fresh.effects(), [])

    def test_restore_stops_where_a_dongle_port_of_the_backup_is_taken(self):
        self.fresh.listening.append("tcp LISTEN 0 511 127.0.0.1:8884 0.0.0.0:*")
        io = fakerun.FakeIO()
        with self.assertRaisesRegex(common.Stop, "not clean enough"):
            self.install(["--restore", self.archive], self.installed.package, io)
        self.assertIn("TCP port 8884", io.text())
        self.assertIn("the backup's dongles need this port", io.text())
        self.assertNotIn("--ports", io.text())
        self.assertEqual(self.fresh.effects(), [])

    def test_restore_keeps_its_own_key_code_and_manifest(self):
        with open(os.path.join(self.installed.package, "update_key.pem"), "w") as f:
            f.write("this release's key\n")
        io = fakerun.FakeIO({"Type a number": "y"})
        self.install(["--restore", self.archive, "--from", fakerun.FROM], self.installed.package, io)
        self.assertEqual(len(io.asked), 1)                  # neither the mail nor the administrator question
        for name in (common.DONGLE_KEY, common.WEB_ENV, common.WEB_CRT):
            self.assertEqual(self.fresh.get(name), self.machine.get(name), name)
        self.assertEqual(self.fresh.get(common.UPDATE_KEY), "this release's key\n")
        manifest = common.Manifest(self.fresh.path(common.MANIFEST))
        self.assertEqual(manifest.values("marker"), [])
        self.assertTrue(manifest.has("state", "finished"))
        self.assertFalse(os.path.exists(self.fresh.path(common.RESTORE_DIR)))

    def test_resumes_during_the_dump_load_without_the_archive(self):
        real = self.fresh.run
        cut = []

        def run(argv, input=None, env=None):
            if input and input.startswith("-- dump") and not cut:
                cut.append(True)
                return common.Result(1, "", "cut")
            return real(argv, input=input, env=env)

        self.fresh.run = run
        with self.assertRaises(common.Stop):
            self.install(["--restore", self.archive], self.installed.package,
                         fakerun.FakeIO({"Type a number": "y"}))
        os.unlink(self.archive)
        again = fakerun.FakeIO({"Enter to go on": ""})
        self.install([], self.installed.package, again)
        self.assertEqual(len(again.asked), 1)
        self.assertEqual((self.fresh.admins, self.fresh.schema), (1, 9))
        self.assertTrue(common.Manifest(self.fresh.path(common.MANIFEST)).has("state", "finished"))


class UpgradeAnswersTest(Base):
    def test_a_rerun_after_a_rollback_asks_nothing_again(self):
        self.machine.put(common.NGINX_CONF, self.machine.get(common.NGINX_CONF) + "# mine\n")
        self.machine.rules.remove("ufw allow 8884/tcp")
        folder = fakerun.package(self.installed.folder, "1.1.0")
        target = self.machine.path(common.OPT_DIR + "/1.1.0")
        real = self.machine.run

        def run(answers):
            shutil.copytree(folder, target, dirs_exist_ok=True)
            self.installed.package = target
            io = fakerun.FakeIO(answers)
            ctx = maintain.installed_run(runner=self.machine, root=self.machine.root, io=io, package=target,
                                         broker_setup=self.installed.broker)
            program.run_upgrade(["--from", "1.0.0"], target, ctx=ctx)
            return io

        self.machine.fail[("systemctl", "restart", "msb-web")] = common.Result(1, "", "no")

        def once(argv, input=None, env=None):
            # The restart fails once, so that the rollback's own restart works.
            result = real(argv, input=input, env=env)
            if argv[:3] == ["systemctl", "restart", "msb-web"]:
                self.machine.fail.pop(("systemctl", "restart", "msb-web"), None)
            return result

        self.machine.run = once
        with self.assertRaisesRegex(common.Stop, "1.0.0 runs again"):
            run({"%s was changed by hand" % common.NGINX_CONF: "y", "This version wants": "y"})
        self.assertIn("# mine", self.machine.get(common.NGINX_CONF))
        self.assertTrue(os.path.exists(self.machine.path(common.UPGRADE_ANSWERS)))
        self.assertEqual(run({}).asked, [])
        self.assertNotIn("# mine", self.machine.get(common.NGINX_CONF))
        self.assertIn("ufw allow 8884/tcp", self.machine.rules)
        self.assertFalse(os.path.exists(self.machine.path(common.UPGRADE_ANSWERS)))

    def test_another_version_is_asked_afresh(self):
        upgrade.Told(self.machine.root, "1.1.0").answer("files", "x", lambda: True)
        self.assertFalse(upgrade.Told(self.machine.root, "1.2.0").answer("files", "x", lambda: False))


class OriginPullTest(Base):
    def cert(self, value, answer="y"):
        ctx = self.installed.run({"Cloudflare must already": answer})
        program.msb_cert(["--origin-pull-ca", value], self.installed.package, ctx=ctx)
        return ctx

    def test_without_a_yes_that_cloudflare_presents_it_nothing_changes(self):
        ca = os.path.join(self.installed.folder, "ca.pem")
        with open(ca, "w") as f:
            f.write(self.installed.cert)
        before = self.machine.get(common.NGINX_CONF)
        ctx = self.cert(ca, answer="")
        self.assertIn("else every visitor is refused", ctx.io.asked[-1])
        self.assertEqual(self.machine.get(common.NGINX_CONF), before)
        self.assertFalse(os.path.exists(self.machine.path(common.PROXY_CA)))

    def test_set_and_removed(self):
        ca = os.path.join(self.installed.folder, "ca.pem")
        with open(ca, "w") as f:
            f.write(self.installed.cert)
        self.cert(ca)
        self.assertIn("ssl_verify_client on;", self.machine.get(common.NGINX_CONF))
        self.assertEqual(self.machine.get(common.PROXY_CA), self.installed.cert)
        # An upgrade writes nginx.conf from the loaded answers: the CA has to be among them.
        self.assertEqual(common.load_answers(self.machine.root).proxy_ca, self.installed.cert)
        self.cert("none")
        self.assertNotIn("ssl_verify_client", self.machine.get(common.NGINX_CONF))
        self.assertFalse(os.path.exists(self.machine.path(common.PROXY_CA)))

    def test_refused_by_nginx_nothing_changes(self):
        ca = os.path.join(self.installed.folder, "ca.pem")
        with open(ca, "w") as f:
            f.write(self.installed.cert)
        before = self.machine.get(common.NGINX_CONF)
        self.machine.fail[("nginx", "-t")] = common.Result(1, "", "bad")
        with self.assertRaisesRegex(common.Stop, "nothing was changed"):
            self.cert(ca)
        self.assertEqual(self.machine.get(common.NGINX_CONF), before)
        self.assertFalse(os.path.exists(self.machine.path(common.PROXY_CA)))

    def test_a_hand_edited_nginx_conf_is_not_overwritten(self):
        self.machine.put(common.NGINX_CONF, self.machine.get(common.NGINX_CONF) + "# mine\n")
        with self.assertRaisesRegex(common.Stop, "changed by hand"):
            self.cert("none")


class UninstallTest(Base):
    def test_removes_what_it_made(self):
        rules_before = self.machine.rules[:-2]
        ctx = self.installed.run({"Uninstall": "y", "Write a last backup": "", "Delete the dongle key": "",
                                  "Delete the website": "y", "Delete the backups": ""})
        maintain.uninstall(ctx)
        self.assertEqual(self.machine.rules, rules_before)
        self.assertEqual(self.machine.get(common.NGINX_CONF), fakerun.fixture("nginx-main.conf"))
        self.assertEqual(self.machine.get(common.BEFORE_RULES), fakerun.fixture("before.rules"))
        # The holding site the gateway replaced was removed at the install: it is back, and its archive stays.
        self.assertTrue(os.path.islink(self.machine.path("/etc/nginx/sites-enabled/holding")))
        archives = [n for n in os.listdir(self.machine.path(common.BACKUP_DIR)) if n.startswith("nginx-leftovers-")]
        self.assertEqual(len(archives), 1)
        self.assertFalse(os.path.exists(self.machine.path(common.CONF_DIR)))
        self.assertTrue(os.path.exists(self.machine.path(common.BACKUP_DIR + "/kept/dongle.key")))
        self.assertFalse(os.path.exists(self.machine.path(common.BACKUP_DIR + "/kept/web.key")))
        self.assertNotIn("msbweb", self.machine.users)

    ANSWERS = {"Uninstall": "y", "Write a last backup": "", "Delete the dongle key": "", "Delete the website": "y"}
    HOLDING = "/etc/nginx/sites-enabled/holding"

    def check_sites_come_back(self, delete_backups):
        # A relative link, as some set-ups make them; the holding site of the fixture is an absolute one.
        self.machine.put("/etc/nginx/sites-available/rel", "server {}\n")
        self.machine.link("/etc/nginx/sites-enabled/rel", "../sites-available/rel")
        leftovers.clean(self.installed.run())
        self.assertFalse(os.path.lexists(self.machine.path("/etc/nginx/sites-enabled/rel")))
        ctx = self.installed.run(dict(self.ANSWERS, **{"Delete the backups": delete_backups}))
        self.machine.calls.clear()
        maintain.uninstall(ctx)
        self.assertEqual(os.readlink(self.machine.path("/etc/nginx/sites-enabled/rel")), "../sites-available/rel")
        self.assertEqual(os.readlink(self.machine.path(self.HOLDING)), "/etc/nginx/sites-available/holding")
        self.assertEqual(self.machine.get("/etc/nginx/sites-available/holding"), fakerun.fixture("nginx-holding-site"))
        argvs = [list(argv) for argv, _, _ in self.machine.calls]
        self.assertLess(argvs.index(["nginx", "-t"]), argvs.index(["systemctl", "restart", "nginx"]))
        kept = os.listdir(self.machine.path(common.BACKUP_DIR + "/kept"))
        self.assertFalse([n for n in kept if n.startswith("nginx-leftovers-")])

    def test_the_earlier_sites_come_back_when_the_backups_stay(self):
        self.check_sites_come_back("")

    def test_the_earlier_sites_come_back_when_the_backups_are_deleted(self):
        self.check_sites_come_back("y")

    def test_an_archive_that_is_not_all_back_outlives_the_backups(self):
        self.machine.put("/etc/nginx/sites-available/holding", "written since\n")
        self.machine.fail[("nginx", "-t")] = common.Result(1, "", "no such file")
        ctx = self.installed.run(dict(self.ANSWERS, **{"Delete the backups": "y"}))
        self.machine.calls.clear()
        maintain.uninstall(ctx)
        self.assertEqual(self.machine.get("/etc/nginx/sites-available/holding"), "written since\n")
        kept = os.listdir(self.machine.path(common.BACKUP_DIR + "/kept"))
        self.assertEqual(len([n for n in kept if n.startswith("nginx-leftovers-")]), 1)
        self.assertIn("does not pass 'nginx -t'", ctx.io.text())
        self.assertNotIn(["systemctl", "restart", "nginx"], self.machine.ran("systemctl"))

    def test_no_means_nothing(self):
        with self.assertRaises(common.Stop):
            maintain.uninstall(self.installed.run({"Uninstall": ""}))
        self.assertEqual(self.machine.effects(), [])


if __name__ == "__main__":
    unittest.main()
