"""Native packaging regressions use synthetic files; never run their fake ELFs."""

import importlib.util
import io
import json
import os
from pathlib import Path
import sys
import tarfile
import tempfile
import unittest
from types import SimpleNamespace
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).parents[1] / "packaging"))
spec = importlib.util.spec_from_file_location(
    "native_smoke", Path(__file__).parents[1] / "packaging/smoke_native.py")
native = importlib.util.module_from_spec(spec)
spec.loader.exec_module(native)


class NativePackageSmokeTest(unittest.TestCase):
    def setUp(self):
        base = "/tmp/opencode" if Path("/tmp/opencode").is_dir() else None
        self.temp = tempfile.TemporaryDirectory(prefix="native fixtures ", dir=base)
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.prefix = self.root / "usr"

    def payload(self, libdir="lib", app_name="trophy"):
        self.libdir = libdir
        for relative in (
            f"bin/{app_name}", f"{libdir}/libTrophy.so",
            "share/applications/io.github.stevenjwheeler.Trophy.desktop",
            f"share/icons/hicolor/scalable/apps/{app_name}.svg",
            f"share/licenses/{app_name}/default-app-icons/LICENSE.md",
            f"share/licenses/{app_name}/default-app-icons/README.md",
        ):
            path = self.prefix / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("fixture")
            path.chmod(0o755 if relative.startswith(("bin/", "lib")) else 0o644)
        path = self.prefix / "share/metainfo/io.github.stevenjwheeler.Trophy.metainfo.xml"
        path.parent.mkdir(parents=True)
        path.write_text('<component><launchable type="desktop-id">'
                        'io.github.stevenjwheeler.Trophy.desktop</launchable></component>')

    def output(self, args):
        if args[0] == "readelf":
            return f" (RUNPATH) Library runpath: [$ORIGIN/../{self.libdir}]"
        return f"libTrophy.so => {self.prefix / self.libdir / 'libTrophy.so'} (0x1234)\n"

    def check(self):
        with patch.object(native, "command", side_effect=self.output):
            return native.check_tree(self.root)

    def test_prefix_with_spaces(self):
        self.payload()
        self.assertEqual(self.check(), self.prefix)

    def test_multilib_prefix(self):
        self.payload("lib/x86_64-linux-gnu")
        self.assertEqual(self.check(), self.prefix)

    def test_arch_recorder_layout(self):
        self.payload(app_name="trophy-recorder")
        self.assertEqual(self.check(), self.prefix)

    def test_installed_arch_recorder_can_share_prefix_with_racing_game(self):
        self.payload(app_name="trophy-recorder")
        (self.prefix / "bin/trophy").write_text("racing fixture")
        with patch.object(native, "command", side_effect=self.output):
            self.assertEqual(native.check_tree(self.root, application_name="trophy-recorder"),
                             self.prefix)
        with self.assertRaisesRegex(RuntimeError, "exactly one application binary"):
            self.check()

    def test_lib64_symlink_to_lib_is_not_a_second_library(self):
        # Arch installs /usr/lib64 as a symlink to /usr/lib.
        self.payload()
        (self.prefix / "lib64").symlink_to(self.prefix / "lib", target_is_directory=True)
        self.assertEqual(self.check(), self.prefix)

    def test_obsolete_compositor_helper_is_rejected(self):
        self.payload()
        (self.prefix / "share/trophy/kwin").mkdir(parents=True)
        with self.assertRaisesRegex(RuntimeError, "Obsolete compositor helper"):
            self.check()

    def test_missing_payload_members(self):
        self.payload()
        files = [p for p in self.prefix.rglob("*") if p.is_file()]
        for path in files:
            with self.subTest(path=path):
                data, mode = path.read_bytes(), path.stat().st_mode
                path.unlink()
                with self.assertRaises(RuntimeError):
                    self.check()
                path.write_bytes(data)
                path.chmod(mode)

    def test_shared_objects_need_read_not_execute_permissions(self):
        self.payload()
        for library in self.prefix.rglob("*.so"):
            library.chmod(0o644)
        self.assertEqual(self.check(), self.prefix)

    def test_unreadable_library(self):
        self.payload()
        (self.prefix / "lib/libTrophy.so").chmod(0o000)
        with self.assertRaisesRegex(RuntimeError, "permissions"):
            self.check()

    def test_nonexecutable_application(self):
        self.payload()
        (self.prefix / "bin/trophy").chmod(0o644)
        with self.assertRaisesRegex(RuntimeError, "executable permissions"):
            self.check()

    def test_external_payload_symlink(self):
        self.payload()
        path = self.prefix / "lib/libTrophy.so"
        path.rename(self.root / "external.so")
        path.symlink_to(self.root / "external.so")
        with self.assertRaisesRegex(RuntimeError, "escapes prefix"):
            self.check()

    def test_wrong_launchable(self):
        self.payload()
        path = self.prefix / "share/metainfo/io.github.stevenjwheeler.Trophy.metainfo.xml"
        path.write_text('<component><launchable type="desktop-id">wrong.desktop</launchable></component>')
        with self.assertRaisesRegex(RuntimeError, "launchable"):
            self.check()

    def test_build_tree_runpath_rejected(self):
        self.payload()
        with patch.object(native, "command", return_value=" (RUNPATH) Library runpath: [/build]"):
            with self.assertRaisesRegex(RuntimeError, "relocatable RUNPATH"):
                native.check_tree(self.root)

    def test_host_library_cannot_mask_missing_local_resolution(self):
        self.payload()
        output = self.output
        with patch.object(native, "command", side_effect=lambda args:
                          output(args) if args[0] == "readelf" else
                          "libTrophy.so => /usr/lib/libTrophy.so (0x1234)"):
            with self.assertRaisesRegex(RuntimeError, "prefix-local"):
                native.check_tree(self.root)

    def test_missing_transitive_dependency(self):
        self.payload()
        output = self.output
        with patch.object(native, "command", side_effect=lambda args:
                          output(args) + ("libmissing.so => not found" if args[0] == "ldd" else "")):
            with self.assertRaisesRegex(RuntimeError, "Missing dependencies"):
                native.check_tree(self.root)

    def test_ambiguous_payload(self):
        self.payload()
        other = self.root / "other/bin/trophy"
        other.parent.mkdir(parents=True)
        other.write_text("fixture")
        with self.assertRaisesRegex(RuntimeError, "exactly one application binary"):
            self.check()

    def test_linkage_commands_clear_loader_overrides(self):
        with patch.dict(os.environ, {"LD_LIBRARY_PATH": "/foreign", "LD_PRELOAD": "/foreign.so",
                                     "LD_AUDIT": "/audit.so", "LC_ALL": "foreign"}):
            with patch.object(native.subprocess, "run", return_value=SimpleNamespace(
                    returncode=0, stdout="output", stderr="")) as run:
                self.assertEqual(native.command(["ldd", "fixture"]), "output")
                env = run.call_args.kwargs["env"]
                for key in ("LD_LIBRARY_PATH", "LD_PRELOAD", "LD_AUDIT"):
                    self.assertNotIn(key, env)
                self.assertEqual(env["LC_ALL"], "C")
                self.assertEqual(run.call_args.kwargs["timeout"], 30)

    def test_failed_inspection_is_not_a_pass(self):
        with patch.object(native.subprocess, "run", return_value=SimpleNamespace(
                returncode=1, stdout="", stderr="not a dynamic executable")):
            with self.assertRaisesRegex(RuntimeError, "ldd failed"):
                native.command(["ldd", "fixture"])

    def archive(self, name, kind=None, link=""):
        path = self.root / "package.tar.xz"
        with tarfile.open(path, "w:xz") as stream:
            member = tarfile.TarInfo(name)
            if kind:
                member.type, member.linkname = kind, link
                stream.addfile(member)
            else:
                member.size = 7
                stream.addfile(member, io.BytesIO(b"fixture"))
        return path

    def test_archive_regular_file(self):
        path = self.archive("package/usr/bin/trophy")
        native.extract_archive(path, self.root / "extract")
        self.assertEqual((self.root / "extract/package/usr/bin/trophy").read_text(), "fixture")

    def test_zstd_archive_regular_file(self):
        path = self.root / "package.pkg.tar.zst"
        try:
            with tarfile.open(path, "w:zst") as stream:
                member = tarfile.TarInfo("package/usr/bin/trophy-recorder")
                member.size = 7
                stream.addfile(member, io.BytesIO(b"fixture"))
        except Exception as error:  # Python without zstd support
            self.skipTest(f"zstd archives unsupported: {error}")
        native.extract_archive(path, self.root / "extract-zstd")
        self.assertEqual((self.root / "extract-zstd/package/usr/bin/trophy-recorder").read_text(), "fixture")

    def test_unsafe_archives(self):
        for name, kind, link in (
            ("../escape", None, ""), ("/absolute", None, ""),
            ("link", tarfile.SYMTYPE, "../../escape"),
            ("hardlink", tarfile.LNKTYPE, "/outside"),
            ("device", tarfile.CHRTYPE, ""),
        ):
            with self.subTest(name=name):
                path = self.archive(name, kind, link)
                with self.assertRaises((RuntimeError, tarfile.TarError)):
                    native.extract_archive(path, self.root / "extract")
        self.assertFalse((self.root / "escape").exists())


if __name__ == "__main__":
    unittest.main()
