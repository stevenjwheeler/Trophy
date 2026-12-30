"""Offline AUR preparation and publication tests. Git writes use local bare repos."""

from io import BytesIO
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).parents[1] / "packaging/arch"))
import prepare_release as prepare
import publish_release as publish


TAG = "v1.2.3"
ASSET = "Trophy-1.2.3-x86_64.pkg.tar.zst"
NATIVE = b"native fixture"
SOURCE = b"source fixture"


def digest(data):
    return hashlib.sha256(data).hexdigest()


class PrepareReleaseTest(unittest.TestCase):
    def run_prepare(self, output, *, draft=False, prerelease=False, manifest_digest=None,
                    corrupt_asset=False, missing=False):
        files = {
            ASSET: NATIVE,
            "SHA256SUMS": f"{manifest_digest or digest(NATIVE)}  {ASSET}\n".encode(),
        }
        assets = [{"name": name, "state": "uploaded", "digest": "sha256:" + digest(data)}
                  for name, data in files.items() if not missing or name != ASSET]

        def command(*args, cwd=None):
            if args[:3] == ("gh", "release", "view"):
                return json.dumps({"tagName": TAG, "isDraft": draft,
                                   "isPrerelease": prerelease, "assets": assets})
            if args[:3] == ("gh", "release", "download"):
                name = args[args.index("--pattern") + 1]
                Path(args[args.index("--output") + 1]).write_bytes(
                    b"tampered" if corrupt_asset and name == ASSET else files[name])
                return ""
            if args[0] == "bsdtar":
                return "pkgname = trophy-recorder\narch = x86_64\npkgver = 1.2.3-2\n"
            self.assertEqual(args, ("makepkg", "--printsrcinfo"))
            self.assertTrue((cwd / "PKGBUILD").is_file())
            return f"pkgbase = {cwd.name}\n"

        with patch.object(prepare, "command", side_effect=command), \
                patch.object(prepare, "urlopen", return_value=BytesIO(SOURCE)):
            prepare.prepare_release(TAG, output)

    def test_both_recipes_pin_verified_release_inputs(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "recipes"
            self.run_prepare(output)
            for name, checksum in zip(publish.PACKAGES, (digest(SOURCE), digest(NATIVE)), strict=True):
                recipe = (output / name / "PKGBUILD").read_text()
                self.assertIn("pkgver=1.2.3\npkgrel=1", recipe)
                self.assertIn(f"sha256sums=('{checksum}')", recipe)
                self.assertEqual((output / name / ".SRCINFO").read_text(), f"pkgbase = {name}\n")
            receipt = json.loads((output / "release.json").read_text())
            self.assertEqual(receipt["tag"], TAG)
            self.assertEqual(receipt["digests"][ASSET], digest(NATIVE))

    def test_unsafe_or_missing_release_inputs_fail_without_output(self):
        cases = [
            ({"draft": True}, "published stable"),
            ({"prerelease": True}, "published stable"),
            ({"missing": True}, "Missing uploaded release asset"),
            ({"corrupt_asset": True}, "Official SHA-256 mismatch"),
            ({"manifest_digest": "0" * 64}, "Release SHA256SUMS does not match"),
        ]
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "recipes"
            for options, message in cases:
                with self.subTest(options=options):
                    with self.assertRaisesRegex(ValueError, message):
                        self.run_prepare(output, **options)
                    self.assertFalse(output.exists())


class PublishReleaseTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="trophy-aur-test-")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.recipes = self.root / "recipes"
        self.remotes = {name: str(self.root / f"{name}.git") for name in publish.PACKAGES}
        self.old = {}
        for name, remote in self.remotes.items():
            self.run_git(self.root, "init", "--bare", "--initial-branch=master", remote)
            checkout = self.root / name
            self.run_git(self.root, "clone", remote, str(checkout))
            self.write_recipe(checkout, name, "1.2.2")
            (checkout / "README").write_text("maintainer file\n")
            self.commit(checkout)
            self.run_git(checkout, "push", "origin", "HEAD:refs/heads/master")
            self.old[name] = self.head(name)
            self.write_recipe(self.recipes / name, name, "1.2.3")

    @staticmethod
    def run_git(cwd, *args):
        return subprocess.check_output(["git", *args], cwd=cwd, text=True,
                                       stderr=subprocess.STDOUT, timeout=15).strip()

    @staticmethod
    def write_recipe(path, name, version):
        path.mkdir(parents=True, exist_ok=True)
        (path / "PKGBUILD").write_text(f"pkgname={name}\npkgver={version}\npkgrel=1\n")
        (path / ".SRCINFO").write_text(
            f"pkgbase = {name}\n\tpkgver = {version}\n\tpkgrel = 1\n\npkgname = {name}\n")

    def commit(self, path):
        self.run_git(path, "add", ".")
        self.run_git(path, "-c", "user.name=Fixture", "-c", "user.email=test@example.org",
                     "commit", "--no-gpg-sign", "-m", "Fixture")

    def head(self, name):
        return self.run_git(self.root, "--git-dir", self.remotes[name], "rev-parse", "master")

    def invoke(self):
        publish.publish_recipes(TAG, self.recipes, self.remotes, "Trophy test", "test@example.org")

    def test_retry_is_idempotent_and_preserves_other_files(self):
        self.invoke()
        published = {name: self.head(name) for name in publish.PACKAGES}
        for name, remote in self.remotes.items():
            self.assertNotEqual(published[name], self.old[name])
            self.assertEqual(self.run_git(self.root, "--git-dir", remote, "show", "master:README"),
                             "maintainer file")
        self.invoke()
        self.assertEqual(published, {name: self.head(name) for name in publish.PACKAGES})

    def test_failed_second_push_resumes_without_rewriting_first_repo(self):
        git = publish.git

        def fail_second(cwd, *args):
            if cwd.name == "trophy-recorder-bin" and args[0] == "push":
                raise subprocess.CalledProcessError(1, "fixture push")
            return git(cwd, *args)

        with patch.object(publish, "git", side_effect=fail_second):
            with self.assertRaises(subprocess.CalledProcessError):
                self.invoke()
        first = self.head("trophy-recorder")
        self.assertNotEqual(first, self.old["trophy-recorder"])
        self.assertEqual(self.head("trophy-recorder-bin"), self.old["trophy-recorder-bin"])
        self.invoke()
        self.assertEqual(self.head("trophy-recorder"), first)
        self.assertNotEqual(self.head("trophy-recorder-bin"), self.old["trophy-recorder-bin"])

    def test_downgrade_or_same_version_change_blocks_both_pushes(self):
        name = "trophy-recorder-bin"
        checkout = self.root / name
        for version in ("1.2.3", "1.2.4"):
            with self.subTest(version=version):
                self.write_recipe(checkout, name, version)
                with (checkout / "PKGBUILD").open("a") as recipe:
                    recipe.write("# independently maintained recipe\n")
                self.commit(checkout)
                self.run_git(checkout, "push", "origin", "HEAD:refs/heads/master")
                with self.assertRaisesRegex(ValueError, "overwrite or downgrade"):
                    self.invoke()
                self.assertEqual(self.head("trophy-recorder"), self.old["trophy-recorder"])


if __name__ == "__main__":
    unittest.main()
