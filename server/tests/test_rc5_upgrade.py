# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""What the upgrade and the restore of 1.0.0-rc5 add on the machine: the broker login binding, the leftovers of an
earlier web server, MariaDB's updates, and the steps after the upgrade."""
import json
import os
import shutil
import tarfile
import unittest
from unittest import mock

from msbsetup import backup, common, leftovers, mosquitto, program, ssh, steps, upgrade
from msbweb import broker as webbroker
from tests import fakerun


class Base(unittest.TestCase):
    def setUp(self):
        self.installed = fakerun.Installed(self)
        self.machine = self.installed.machine
        self.broker = self.installed.broker

    def new_run(self):
        folder = fakerun.package(self.installed.folder, "1.1.0") if not os.path.isdir(
            os.path.join(self.installed.folder, "package-1.1.0")) else os.path.join(self.installed.folder,
                                                                                    "package-1.1.0")
        shutil.copytree(folder, self.machine.path(common.OPT_DIR + "/1.1.0"), dirs_exist_ok=True)
        self.installed.package = self.machine.path(common.OPT_DIR + "/1.1.0")
        return self.installed.run()

    def apply(self, ctx):
        upgrade.apply(ctx, "1.1.0", "1.0.0", lambda name: False, lambda text: False,
                      make_backup=lambda: backup.make(ctx.runner, ctx.root),
                      restore_database=lambda archive: backup.load_dump(ctx, archive))

    def current(self):
        return os.readlink(self.machine.path(common.CURRENT))

    def fail_once(self, *argv):
        """That command fails the first time it is run."""
        real = self.machine.run
        self.machine.fail[argv] = common.Result(1, "", "no")

        def run(words, input=None, env=None):
            result = real(words, input=input, env=env)
            if tuple(words[:len(argv)]) == argv:
                self.machine.fail.pop(argv, None)
            return result

        self.machine.run = run


class Binding(Base):
    def test_upgrade_binds_with_the_broker_stopped(self):
        order = []
        bind = self.broker.bind_web_client

        def bound(path, client_id):
            order.extend(argv[:3] for argv, _, _ in self.machine.calls if argv[0] == "systemctl")
            return bind(path, client_id)

        self.broker.bind_web_client = bound
        self.apply(self.new_run())
        self.assertEqual(self.broker.binding, mosquitto.APP_CLIENT_ID)
        self.assertEqual(order[-1], ("systemctl", "stop", "mosquitto"))

    def test_a_failed_upgrade_puts_the_binding_back(self):
        ctx = self.new_run()
        self.fail_once("nginx", "-t")
        self.broker.calls.clear()
        self.broker.binding = None
        before = []   # the last systemctl command ahead of each edit of the login file
        bind = self.broker.bind_web_client

        def bound(path, client_id):
            before.append([argv[:3] for argv, _, _ in self.machine.calls if argv[0] == "systemctl"][-1])
            return bind(path, client_id)

        self.broker.bind_web_client = bound
        with self.assertRaisesRegex(common.Stop, "1.0.0 runs again"):
            self.apply(ctx)
        self.assertIsNone(self.broker.binding)
        self.assertEqual([c for c in self.broker.calls if c[0] == "bind"],
                         [("bind", mosquitto.APP_CLIENT_ID), ("bind", None)])
        self.assertEqual(before, [("systemctl", "stop", "mosquitto")] * 2)

    def test_a_login_file_that_cannot_be_put_back_stops_nothing(self):
        ctx = self.new_run()
        self.fail_once("nginx", "-t")
        calls = []

        def bind(path, client_id):
            calls.append(client_id)
            if len(calls) == 2:
                raise ValueError("damaged")

        self.broker.bind_web_client = bind
        with self.assertRaisesRegex(common.Stop, "1.0.0 runs again"):
            self.apply(ctx)
        self.assertEqual((len(calls), self.current()), (2, common.OPT_DIR + "/1.0.0"))
        self.assertTrue(any(sql.startswith("-- dump") for sql in self.machine.sql))

    def test_the_bound_field_alone_is_edited(self):
        path = os.path.join(self.installed.folder, "dynsec.json")
        content = {"clients": [{"username": "msbweb", "password": "h", "roles": []}, {"username": "ab" * 16}]}
        with open(path, "w") as f:
            json.dump(content, f)
        os.chmod(path, 0o600)
        self.assertIsNone(mosquitto.bind_web_client(path, "msb-web-local"))
        self.assertEqual(mosquitto.bind_web_client(path, "msb-web-local"), "msb-web-local")
        with open(path) as f:
            now = json.load(f)
        self.assertEqual(now["clients"][0].pop("clientid"), "msb-web-local")
        self.assertEqual((now, os.stat(path).st_mode & 0o777), (content, 0o600))
        self.assertEqual(mosquitto.bind_web_client(path, None), "msb-web-local")
        self.assertIsNone(mosquitto.bind_web_client(path, None))
        with open(path) as f:
            self.assertEqual(json.load(f), content)

    def test_web_app_and_installer_name_the_same_client_id(self):
        self.assertEqual((webbroker.APP_CLIENT_ID, webbroker.WEB_USER),
                         (mosquitto.APP_CLIENT_ID, mosquitto.WEB_USER))

    def test_restore_of_an_earlier_backup_binds_and_closes_sign_up(self):
        self.machine.schema = 3
        archive = backup.make(self.machine, self.machine.root)
        folder = os.path.join(self.installed.folder, "unpacked")
        os.makedirs(folder)
        backup.unpack(archive, folder, "1.0.0")
        self.broker.binding = None
        self.machine.sql.clear()
        backup.restore_here(self.installed.run(), folder)
        self.assertEqual((self.broker.binding, self.machine.schema), (mosquitto.APP_CLIENT_ID, 9))
        self.assertTrue(any("'signup', 'off'" in sql for sql in self.machine.sql))


class RestoreKeepsOriginPulls(Base):
    def test_a_backup_from_before_origin_pulls_leaves_them_on(self):
        archive = backup.make(self.machine, self.machine.root)
        ca = os.path.join(self.installed.folder, "ca.pem")
        with open(ca, "w") as f:
            f.write(self.installed.cert)
        program.msb_cert(["--origin-pull-ca", ca], self.installed.package,
                         ctx=self.installed.run({"Cloudflare must already": "y"}))
        folder = os.path.join(self.installed.folder, "unpacked")
        os.makedirs(folder)
        backup.unpack(archive, folder, "1.0.0")
        ctx = self.installed.run()
        backup.restore_here(ctx, folder)
        self.assertIn("ssl_verify_client on;", self.machine.get(common.NGINX_CONF))
        self.assertEqual(self.machine.get(common.PROXY_CA), self.installed.cert)
        self.assertIn("the one in force here stays", ctx.io.text())


class ResumedRestore(Base):
    def test_the_broker_is_stopped_before_its_file_is_copied(self):
        self.machine.put(common.RESTORE_DIR + "/dynamic-security.json", "{}")
        self.machine.put(common.RESTORE_DIR + "/dongle.key", self.machine.get(common.DONGLE_KEY))
        self.machine.put(common.RESTORE_DIR + "/dongle.crt", self.machine.get(common.DONGLE_CRT))
        ctx = self.installed.run()
        ctx.restore = True
        self.machine.calls.clear()
        stopped = []
        copy = shutil.copyfile

        def copied(source, target):
            if target.endswith("dynamic-security.json"):
                stopped.append(["systemctl", "stop", "mosquitto"] in self.machine.ran("systemctl"))
            return copy(source, target)

        with mock.patch.object(steps.shutil, "copyfile", copied):
            steps.step4_broker(ctx)
        self.assertEqual(stopped, [True])


class AfterTheUpgrade(Base):
    def test_a_failing_step_leaves_the_new_version(self):
        for name, module, attribute in (("old web server files", leftovers, "clean"), ("SSH", ssh, "harden")):
            with self.subTest(step=name), mock.patch.object(module, attribute, side_effect=common.Stop("boom")):
                ctx = self.new_run()
                self.apply(ctx)
                self.assertEqual(self.current(), common.OPT_DIR + "/1.1.0")
                self.assertIn("Not done, %s: boom" % name, ctx.io.text())

    def test_it_says_that_sign_up_is_closed_and_how_to_open_it(self):
        ctx = self.new_run()
        self.apply(ctx)
        self.assertIn("msb-signup on", ctx.io.text())

    def test_the_new_programs_are_linked_and_the_broker_limit_is_32(self):
        self.apply(self.new_run())
        for name in ("msb-release", "msb-signup", "msb-totp", "msb-ssh-harden"):
            self.assertTrue(os.path.islink(self.machine.path(common.SBIN + "/" + name)), name)
        self.assertIn("--connlimit-above 32 ", self.machine.get(common.BEFORE_RULES))

    def test_origin_pulls_stay_on_over_an_upgrade(self):
        ca = os.path.join(self.installed.folder, "ca.pem")
        with open(ca, "w") as f:
            f.write(self.installed.cert)
        self.assertIn(common.SBIN + "/msb-cert", common.Manifest(self.machine.path(common.MANIFEST)).values("link"))
        program.msb_cert(["--origin-pull-ca", ca], self.installed.package,
                         ctx=self.installed.run({"Cloudflare must already": "y"}))
        self.apply(self.new_run())
        self.assertIn("ssl_verify_client on;", self.machine.get(common.NGINX_CONF))
        self.assertEqual(self.machine.get(common.PROXY_CA), self.installed.cert)


class MariadbUpdates(Base):
    FROM_MARIADB = "mariadb-server:\n  500 https://deb.mariadb.org/11.8/ubuntu resolute/main amd64 Packages\n"

    def test_only_with_mariadbs_own_repository(self):
        self.apply(self.new_run())
        self.assertFalse(os.path.exists(self.machine.path(common.UNATTENDED)))
        self.machine.apt_policy = self.FROM_MARIADB
        self.apply(self.new_run())
        self.assertIn('"site=deb.mariadb.org";', self.machine.get(common.UNATTENDED))

    def test_a_rolled_back_upgrade_takes_it_away(self):
        self.machine.apt_policy = self.FROM_MARIADB
        ctx = self.new_run()
        self.fail_once("systemctl", "restart", "msb-web")
        with self.assertRaises(common.Stop):
            self.apply(ctx)
        self.assertFalse(os.path.exists(self.machine.path(common.UNATTENDED)))


class Leftovers(Base):
    """The install took nginx.conf over: the holding site's files are read no more."""

    def setUp(self):
        super().setUp()
        self.machine.put("/etc/nginx/conf.d/old.conf", "server {}\n")
        self.machine.put(leftovers.OLD_KEY, "not read by anybody\n")

    def clean(self):
        return leftovers.clean(self.installed.run())

    def test_removed_and_archived_and_a_second_run_does_nothing(self):
        removed = self.clean()
        self.assertEqual(sorted(removed), ["/etc/nginx/conf.d/old.conf", leftovers.OLD_KEY])
        self.assertFalse(os.path.exists(self.machine.path("/etc/nginx/conf.d/old.conf")))
        self.assertFalse(os.path.exists(self.machine.path(leftovers.OLD_KEY)))
        folder = self.machine.path(common.BACKUP_DIR)
        held = set()
        for name in os.listdir(folder):
            if name.startswith("nginx-leftovers-"):
                self.assertEqual(os.stat(os.path.join(folder, name)).st_mode & 0o777, 0o600)
                with tarfile.open(os.path.join(folder, name)) as archive:
                    held |= set(archive.getnames())
        self.assertIn("etc/nginx/conf.d/old.conf", held)
        self.assertIn("etc/nginx/sites-enabled/holding", held)    # removed by the install itself
        self.assertFalse([n for n in held if n.endswith(".key")])
        self.assertEqual(self.clean(), [])

    def test_what_nginx_reads_stays(self):
        text = "include /etc/nginx/conf.d/*.conf;\nssl_certificate_key %s;\n" % leftovers.OLD_KEY
        self.machine.put(common.NGINX_CONF, text)
        ctx = self.installed.run()
        ctx.manifest.record("sum", [common.NGINX_CONF, steps.digest(text)])
        self.assertEqual(leftovers.clean(ctx), [])
        self.assertTrue(os.path.exists(self.machine.path(leftovers.OLD_KEY)))
        self.assertTrue(os.path.exists(self.machine.path("/etc/nginx/conf.d/old.conf")))

    def test_nothing_where_nginx_cannot_tell(self):
        self.machine.fail[("nginx", "-T")] = common.Result(1, "", "bad")
        self.assertEqual(self.clean(), [])
        self.assertTrue(os.path.exists(self.machine.path(leftovers.OLD_KEY)))

    def test_nothing_where_nginx_conf_was_edited(self):
        self.machine.put(common.NGINX_CONF, self.machine.get(common.NGINX_CONF) + "# mine\n")
        self.assertEqual(self.clean(), [])


if __name__ == "__main__":
    unittest.main()
