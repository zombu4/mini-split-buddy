# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Regression tests for the findings of the 85th and 100th reviews of the server."""
import asyncio
import os
import subprocess
import sys
import tarfile
import tempfile
import textwrap
import unittest
from unittest import mock

from tests import SERVER, fakerun, test_presence
from tests.apphelper import AppCase
from tests.test_review33 import Installed
from msbweb import data, limits, locks
from msbsetup import backup, common, leftovers, program, ssh, upgrade

# The program of LockAcrossExec: takes the lock, becomes itself by exec, and holds on until a line arrives.
HANDOVER = textwrap.dedent("""
    import os, sys
    sys.path.insert(0, sys.argv[2])
    from msbsetup import common
    root = sys.argv[1]
    if len(sys.argv) == 3:
        with common.exclusive(root) as lock:
            common.leave_lock(lock)
            os.execv(sys.executable, [sys.executable, __file__, root, sys.argv[2], "second"])
    with common.exclusive(root, inherited=True) as lock:
        assert common.LOCK_ENV not in os.environ and not os.get_inheritable(lock)
        print("held", flush=True)
        sys.stdin.readline()
""")


class Staged(Installed):
    """An installation and the archive of a release 1.1.0."""

    def setUp(self):
        super().setUp()
        folder = fakerun.package(os.path.join(self.installed.folder, "release"), "1.1.0")
        self.archive = os.path.join(self.installed.folder, "msb-server-1.1.0.tar.gz")
        with tarfile.open(self.archive, "w:gz") as out:
            for name in os.listdir(folder):
                out.add(os.path.join(folder, name), arcname=name)
        self.target = self.machine.path(common.OPT_DIR + "/1.1.0")

    def mark(self):
        path = os.path.join(self.target, "first-run")
        with open(path, "w") as f:
            f.write("x")
        return path


class TwoUpgrades(Staged):
    """Important 1: nothing of a second upgrade happens while a first one is at work."""

    def front(self, execute):
        """msb-upgrade for 1.1.0, with the signature left out."""
        with mock.patch.object(upgrade, "verify", return_value="1.1.0"):
            program.msb_upgrade(["--archive", self.archive], self.installed.package, execute=execute,
                                ctx=self.installed.run())

    def refused(self, mark):
        ran = []
        with self.assertRaisesRegex(common.Stop, "an upgrade or another change is running"):
            self.front(lambda *a: ran.append(a))
        self.assertEqual(ran, [])
        self.assertTrue(os.path.exists(mark), "the first upgrade's folder was replaced")

    def test_a_second_one_is_refused_while_the_first_hands_over(self):
        seen = []

        def paused(*args):
            self.refused(self.mark())
            seen.append(True)

        self.front(paused)
        self.assertEqual(seen, [True])
        self.assertNotIn("MSB_UPGRADE_LOCK_FD", os.environ)

    def test_a_second_one_is_refused_once_the_first_has_moved_the_links(self):
        self.front(lambda *a: None)
        mark, seen = self.mark(), []
        self.installed.package = self.target
        ctx = self.installed.run()

        def during():
            self.assertIn("/1.1.0/", os.readlink(self.machine.path(common.SBIN + "/msb-upgrade")))
            self.refused(mark)
            seen.append(True)
            return backup.make(ctx.runner, ctx.root)

        self.apply(ctx, make_backup=during)
        self.assertEqual(seen, [True])

    def test_a_link_that_cannot_be_moved_puts_the_moved_ones_back(self):
        ctx = self.new_run()
        real, moved = os.replace, []

        def third_fails(source, target):
            if str(source).endswith(".new") and os.path.islink(source) and "/1.1.0/" in os.readlink(source):
                if len(moved) == 2:
                    raise OSError("no")
                moved.append(target)
            real(source, target)

        with mock.patch.object(os, "replace", third_fails), self.assertRaises(OSError):
            self.apply(ctx)
        self.assertEqual(len(moved), 2)
        for where in moved:
            self.assertTrue(os.readlink(where).startswith(common.CURRENT), os.readlink(where))

    def test_what_a_cut_run_left_stays_until_its_successor_is_complete(self):
        os.makedirs(self.target)
        old = self.mark()
        with mock.patch.object(upgrade.tarfile, "open", side_effect=OSError("cut")), self.assertRaises(OSError):
            upgrade.unpack(self.archive, "1.1.0", self.machine.root)
        self.assertTrue(os.path.exists(old), "removed before its successor was complete")
        upgrade.unpack(self.archive, "1.1.0", self.machine.root)
        self.assertFalse(os.path.exists(old))
        self.assertTrue(os.path.isfile(os.path.join(self.target, "VERSION")))
        self.assertEqual([n for n in os.listdir(os.path.dirname(self.target)) if n.startswith(".unpack-")], [])


class AfterTheCommit(Installed):
    """Final check 100, Important 1: the lock is held until the last change of the upgrade is made."""

    def test_it_is_held_through_the_work_that_follows(self):
        ctx, seen = self.new_run(), []

        def held(part):
            def check(*args):
                with self.assertRaises(common.Stop), common.exclusive(ctx.root):
                    pass
                seen.append(part)
            return check

        with mock.patch.object(leftovers, "clean", held("leftovers")), mock.patch.object(ssh, "harden", held("ssh")), \
                mock.patch.object(upgrade.Told, "forget", held("answers")):
            program.run_upgrade(["--from", "1.0.0"], self.installed.package, ctx=ctx)
        self.assertEqual(seen, ["leftovers", "ssh", "answers"])
        with common.exclusive(ctx.root):
            pass


class Publication(Staged):
    """Final check 100, Important 2: the last complete staged release is never lost."""

    def publish(self):
        return upgrade.unpack(self.archive, "1.1.0", self.machine.root)

    def earlier(self):
        os.makedirs(self.target)
        return self.mark()

    def failing(self, error, also_the_restore=False):
        real = os.rename

        def rename(source, target):
            if target == self.target and (also_the_restore or os.path.basename(source) == "new"):
                raise error
            real(source, target)

        return mock.patch.object(os, "rename", rename)

    def leftovers_of_a_run(self):
        return [n for n in os.listdir(os.path.dirname(self.target)) if n.startswith((".unpack-", ".aside-"))]

    def test_a_publication_that_fails_puts_the_earlier_copy_back(self):
        old = self.earlier()
        for error in (OSError("no"), KeyboardInterrupt()):
            with self.failing(error), self.assertRaises(type(error)):
                self.publish()
            self.assertTrue(os.path.exists(old), "the earlier copy is gone")
            self.assertEqual(self.leftovers_of_a_run(), [])

    def test_a_copy_that_cannot_be_put_back_is_kept_for_the_next_run(self):
        old = self.earlier()
        with self.failing(OSError("no"), True), self.assertRaisesRegex(common.Stop, "is kept at"):
            self.publish()
        self.assertEqual(self.leftovers_of_a_run(), [".aside-1.1.0"])
        with mock.patch.object(upgrade.tarfile, "open", side_effect=OSError("cut")), self.assertRaises(OSError):
            self.publish()
        self.assertTrue(os.path.exists(old))
        self.assertEqual(self.leftovers_of_a_run(), [])

    def test_no_operator_link_names_the_folder_while_it_is_away(self):
        self.earlier()
        link = self.machine.path(common.SBIN + "/msb-upgrade")
        os.unlink(link)
        os.symlink(common.OPT_DIR + "/1.1.0/setup/msb-upgrade", link)
        real, seen = os.rename, []

        def rename(source, target):
            real(source, target)
            if source == self.target:
                seen.append(os.readlink(link))

        with mock.patch.object(os, "rename", rename):
            self.publish()
        self.assertEqual(seen, [common.CURRENT + "/setup/msb-upgrade"])
        self.assertEqual(self.leftovers_of_a_run(), [])


class LockAcrossExec(unittest.TestCase):
    """Important 1: the lock of msb-upgrade is the lock of the setup/upgrade it becomes."""

    def test_it_is_held_without_a_gap_through_a_real_exec(self):
        with tempfile.TemporaryDirectory() as root:
            script = os.path.join(root, "handover.py")
            with open(script, "w") as f:
                f.write(HANDOVER)
            child = subprocess.Popen([sys.executable, script, root, str(SERVER / "setup")], stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, text=True)
            try:
                self.assertEqual(child.stdout.readline(), "held\n")
                with self.assertRaises(common.Stop), common.exclusive(root):
                    pass
            finally:
                child.communicate("\n", timeout=30)
            self.assertEqual(child.returncode, 0)
            with common.exclusive(root):
                pass


class FloodOfAFormerLogin(AppCase):
    """Important 2: what a former login sent imposes nothing on the new one."""

    linked = test_presence.Retired.linked

    def few(self):
        real = limits.number
        patch = mock.patch.object(limits, "number", lambda name: 5 if name == "messages_flood" else real(name))
        patch.start()
        self.addCleanup(patch.stop)

    async def unblocked(self, user, login, ref):
        store = self.services.store
        await store.drain()
        await asyncio.gather(*list(store._tasks), return_exceptions=True)
        row = await data.dongle_any_state(self.db, user.id, ref)
        self.assertFalse(row.blocked())
        self.assertTrue(self.broker.clients[login]["enabled"])

    def flood(self, login, count):
        for _ in range(count):
            self.broker.deliver(f"msb/d/{login}/up/state", b"{}")

    async def test_a_block_that_waits_while_the_password_changes(self):
        user, login, ref = await self.linked()
        self.few()
        async with locks.login(login):
            self.flood(login, 5)
            await asyncio.sleep(0.05)                       # the block waits for the lock
            await self.broker.set_password(login, "new")
        await self.unblocked(user, login, ref)

    async def test_the_count_starts_again_with_the_new_password(self):
        user, login, ref = await self.linked()
        self.few()
        self.flood(login, 4)
        await self.services.store.drain()
        await self.broker.set_password(login, "new")
        self.flood(login, 1)
        await self.unblocked(user, login, ref)

    async def test_the_present_login_is_still_blocked(self):
        user, login, ref = await self.linked()
        self.few()
        self.flood(login, 5)
        await self.services.store.drain()
        await asyncio.gather(*list(self.services.store._tasks))
        self.assertTrue((await data.dongle_any_state(self.db, user.id, ref)).blocked())


class PausedWrite(AppCase):
    """Minor 1: a write of the former login does not land after the new password."""

    linked = test_presence.Retired.linked

    async def paused(self, name, kind, payload):
        user, login, ref = await self.linked()
        real, gate, reached, order = getattr(data, name), asyncio.Event(), asyncio.Event(), []

        async def slow(*args):
            reached.set()
            await gate.wait()                               # as if no database connection was free
            await real(*args)
            order.append("written")

        async def relink():
            async with locks.account(user.id):
                await self.services.devices.move_and_add(login, "new", user.id)
            order.append("new password")

        with mock.patch.object(data, name, slow):
            self.broker.deliver(f"msb/d/{login}/up/{kind}", payload)
            await asyncio.wait_for(reached.wait(), 5)
            task = asyncio.create_task(relink())
            await asyncio.sleep(0.2)
            gate.set()
            await asyncio.wait_for(task, 5)
            await self.services.store.drain()
        self.assertEqual(order[:2], ["written", "new password"])

    async def test_the_hello(self):
        await self.paused("set_hello", "hello", b'{"fw":"old","proto":1,"name":"old"}')

    async def test_the_last_seen_time(self):
        await self.paused("set_last_seen", "online", b"1")

    async def test_nothing_is_written_after_the_new_password(self):
        user, login, ref = await self.linked()
        store, written = self.services.store, []

        async def noted(*args):
            written.append(args)

        with mock.patch.object(data, "set_hello", noted), mock.patch.object(data, "set_last_seen", noted):
            async with locks.login(login):
                self.broker.deliver(f"msb/d/{login}/up/hello", b'{"fw":"old","proto":1}')
                await asyncio.sleep(0.1)                    # the write waits for the lock
                await self.broker.set_password(login, "new")
            await store.drain()
        self.assertEqual(written, [])


if __name__ == "__main__":
    unittest.main()
