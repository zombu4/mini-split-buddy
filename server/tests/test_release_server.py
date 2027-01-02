# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The server release tools and the signed upgrade (design 10.6), with keys made in a temporary folder."""
import json
import os
import shutil
import sys
import tarfile
import tempfile
import unittest

from msbsetup import common, program, upgrade
from tests import SERVER, fakerun

sys.path.insert(0, str(SERVER.parent / "tools"))
import make_server_key  # noqa: E402
import pack_server  # noqa: E402
import relsign  # noqa: E402
import sign_server  # noqa: E402


def no_passphrase(prompt):
    return ""


def release(tag, draft=False, assets=None):
    """A release as GitHub's API lists it, with the assets a server release has."""
    version = tag.split("-v", 1)[-1]
    names = assets if assets is not None else upgrade.asset_names(version)
    return {"tag_name": tag, "draft": draft, "assets": [{"name": n} for n in names]}


class ToolBase(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = folder.name
        self.repo = os.path.join(self.folder, "repo")
        os.makedirs(os.path.join(self.repo, "server"))
        self.key = os.path.join(self.folder, "update.pem")
        self.public = make_server_key.run(self.key, repo=self.repo, prompt=no_passphrase)

    def release(self, version="1.2.3"):
        path, _ = pack_server.build(version, os.path.join(self.folder, "out"), str(SERVER))
        return path

    def sign(self, archive):
        return sign_server.sign(self.key, archive, repo=self.repo, prompt=no_passphrase)


class ToolTest(ToolBase):
    def test_key_inside_the_repository_is_refused(self):
        with self.assertRaises(relsign.ReleaseError):
            make_server_key.run(os.path.join(self.repo, "k.pem"), repo=self.repo, prompt=no_passphrase)
        with self.assertRaises(relsign.ReleaseError):
            make_server_key.run(self.key, repo=self.repo, prompt=no_passphrase)     # it exists already

    def test_archive(self):
        path = self.release()
        with tarfile.open(path) as archive:
            members = {m.name: m for m in archive.getmembers()}
            self.assertEqual(archive.extractfile("VERSION").read(), b"1.2.3\n")
        self.assertNotIn("install.sh", members)
        self.assertFalse([n for n in members if n.startswith("tests")])
        self.assertEqual(members["setup/install"].mode, 0o755)
        self.assertEqual(members["setup/msbsetup/steps.py"].mode, 0o644)
        with open(path, "rb") as f:
            first = f.read()
        with open(self.release(), "rb") as f:
            self.assertEqual(f.read(), first)

    def test_lines_of_install_sh(self):
        script = os.path.join(self.folder, "install.sh")
        shutil.copy(SERVER / "install.sh", script)
        pack_server.write_lines(script, "1.2.3", "a" * 64)
        with open(script) as f:
            text = f.read()
        self.assertIn('\nMSB_VERSION="1.2.3"\n', text)
        self.assertIn('\nMSB_SHA256="%s"\n' % ("a" * 64), text)
        with open(SERVER / "install.sh") as f:
            self.assertIn('\nMSB_VERSION=""\n', f.read())

    def test_signature(self):
        archive = self.release()
        sig = self.sign(archive)
        self.assertEqual(upgrade.verify(archive, sig, self.public), "1.2.3")
        os.rename(sig, sig + ".away")
        with self.assertRaisesRegex(common.Stop, "no signature"):
            upgrade.verify(archive, sig, self.public)
        os.rename(sig + ".away", sig)
        with open(archive, "ab") as f:
            f.write(b"x")
        with self.assertRaisesRegex(common.Stop, "does not verify"):
            upgrade.verify(archive, sig, self.public)

    def test_wrong_key(self):
        other = os.path.join(self.folder, "other.pem")
        repo = os.path.join(self.folder, "repo2")
        os.makedirs(os.path.join(repo, "server"))
        other_public = make_server_key.run(other, repo=repo, prompt=no_passphrase)
        archive = self.release()
        with self.assertRaisesRegex(relsign.ReleaseError, "does not belong"):
            sign_server.sign(other, archive, repo=self.repo, prompt=no_passphrase)
        self.assertFalse(os.path.exists(archive + ".sig"))
        self.sign(archive)
        with self.assertRaisesRegex(common.Stop, "does not verify"):
            upgrade.verify(archive, archive + ".sig", other_public)

    def test_older_or_equal_is_refused(self):
        for version in ("1.0.0", "0.9.9", "1.0.0-rc1"):
            with self.assertRaises(common.Stop):
                upgrade.check_newer(version, "1.0.0")
        upgrade.check_newer("1.0.0", "1.0.0-rc2")
        upgrade.check_newer("1.0.10", "1.0.9")

    def test_published_release(self):
        assets = [{"name": "msb-server-1.0.0.tar.gz"}, {"name": "msb-server-1.0.0.tar.gz.sig"}]
        published = {"prerelease": True, "draft": False, "assets": assets}
        latest = {"tag_name": "v2.5.0"}

        def get(url):
            return latest if url.endswith("/latest") else published

        sign_server.check_published("server-v1.0.0", get)
        published["prerelease"] = False
        with self.assertRaises(relsign.ReleaseError):
            sign_server.check_published("server-v1.0.0", get)
        published["prerelease"], latest["tag_name"] = True, "server-v1.0.0"
        with self.assertRaises(relsign.ReleaseError):
            sign_server.check_published("server-v1.0.0", get)


class MsbUpgradeTest(ToolBase):
    def test_nothing_changes_unless_signed_and_newer(self):
        installed = fakerun.Installed(self)
        with open(self.public) as f:
            installed.machine.put(common.UPDATE_KEY, f.read())
        archive = self.release("1.0.0")                    # equal to the installed one
        ran = []

        def upgrade_to(path):
            program.msb_upgrade(["--archive", path], installed.package, execute=lambda *a: ran.append(a),
                                ctx=installed.run())

        with common.exclusive(installed.machine.root):      # msb-upgrade's lock file, empty, in /run
            pass
        before = installed.machine.tree()
        with self.assertRaisesRegex(common.Stop, "no signature"):
            upgrade_to(archive)
        self.sign(archive)
        with self.assertRaisesRegex(common.Stop, "not higher"):
            upgrade_to(archive)
        self.assertEqual((installed.machine.tree(), ran), (before, []))
        newer = self.release("1.1.0")
        self.sign(newer)
        upgrade_to(newer)
        self.assertEqual(ran[0][1][2:], [installed.machine.path(common.OPT_DIR + "/1.1.0/setup/upgrade"),
                                         "--from", "1.0.0"])


class PickTest(unittest.TestCase):
    def test_pick(self):
        pages = [[release("server-v1.0.0"), release("v9.0.0"), release("server-v3.0.0", draft=True),
                  release("server-v2.0.0-rc1")],
                 [release("server-v1.2.0"), release("server-v1.10.0"),
                  release("server-v5.0.0", assets=["msb-server-5.0.0.tar.gz"]), release("server-vnext")]]
        self.assertEqual(upgrade.pick_release(pages), "1.10.0")
        self.assertIsNone(upgrade.pick_release([[release("v1.0.0")]]))

    def test_pages_follow_next_and_stop_on_an_unreadable_one(self):
        machine = fakerun.FakeMachine()
        self.addCleanup(machine.close)
        first = upgrade.RELEASES + "?per_page=100"
        second = upgrade.RELEASES + "?per_page=100&page=2"
        machine.pages = {first: ('HTTP/2 200\r\nlink: <%s>; rel="next"' % second,
                                 json.dumps([release("server-v1.0.0")])),
                         second: ("HTTP/2 200", json.dumps([release("server-v1.1.0")]))}
        self.assertEqual(upgrade.pick_release(upgrade.release_pages(machine)), "1.1.0")
        machine.pages[second] = ("HTTP/2 200", "<html>")
        with self.assertRaises(common.Stop):
            upgrade.pick_release(upgrade.release_pages(machine))


if __name__ == "__main__":
    unittest.main()
