"""Check a trusted Trophy native prefix or tar.xz on the build host, without installing it.

This executes ldd and the packaged application: do not use with untrusted packages.
It does not prove package-manager dependencies or compatibility on another distro.
"""

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import tarfile
import tempfile
import xml.etree.ElementTree as ET

from smoke_appimage import smoke


def command(arguments):
    env = os.environ.copy()
    for key in ("LD_LIBRARY_PATH", "LD_PRELOAD", "LD_AUDIT"):
        env.pop(key, None)
    env["LC_ALL"] = "C"
    result = subprocess.run(arguments, env=env, capture_output=True, text=True, timeout=30)
    if result.returncode:
        raise RuntimeError(f"{arguments[0]} failed for {arguments[-1]}: {result.stdout}{result.stderr}")
    return result.stdout


def required(prefix, relative, executable=False):
    path = prefix / relative
    if not path.resolve().is_relative_to(prefix.resolve()):
        raise RuntimeError(f"Payload escapes prefix: {relative}")
    if not path.is_file() or path.stat().st_size == 0:
        raise RuntimeError(f"Payload missing or empty: {relative}")
    if not path.stat().st_mode & 0o444:
        raise RuntimeError(f"Payload lacks readable permissions: {relative}")
    if executable and path.stat().st_mode & 0o111 != 0o111:
        raise RuntimeError(f"Payload lacks executable permissions: {relative}")
    return path


def find_binary(prefix, application_name=None):
    """The one application binary in a payload: bin/trophy, or the Arch
    package's bin/trophy-recorder (renamed to avoid the AUR racing game
    installed as trophy)."""
    names = (application_name,) if application_name else ("trophy", "trophy-recorder")
    found = [prefix / "bin" / name for name in names
             if (prefix / "bin" / name).is_file()]
    if len(found) != 1:
        raise RuntimeError(f"Expected exactly one application binary, found {len(found)}")
    return found[0]


def check_tree(root, *, application_name=None):
    # Accept a prefix, DESTDIR tree, or CPack's single enclosing directory.
    names = (application_name,) if application_name else ("trophy", "trophy-recorder")
    binaries = [binary for name in names for binary in root.rglob(f"bin/{name}")]
    if len(binaries) != 1:
        raise RuntimeError(f"Expected exactly one application binary, found {len(binaries)}")
    prefix = binaries[0].parent.parent
    if (prefix / "share/trophy/kwin").exists():
        raise RuntimeError("Obsolete compositor helper bundled: share/trophy/kwin")
    binary = binaries[0]
    required(prefix, f"bin/{binary.name}", executable=True)
    # The Arch package renames the icon and license tree with the binary.
    app_name = binary.name
    # Arch symlinks /usr/lib64 to /usr/lib, so the same library can match
    # through both spellings; deduplicate by resolved path, but remember
    # every spelling for the RUNPATH check below.
    matches = list(prefix.glob("lib*/**/libTrophy.so"))
    libraries = sorted({path.resolve(): path for path in matches}.values())
    libdirs = {path.parent.relative_to(prefix) for path in matches}
    if len(libraries) != 1:
        raise RuntimeError(f"Expected exactly one libTrophy.so, found {len(libraries)}")
    libdir = libraries[0].parent.relative_to(prefix)
    # Shared objects need read access, not filesystem execute bits. Debian's
    # Qt/CMake install policy legitimately installs libraries as 0644.
    elfs = [binary, required(prefix, libdir / "libTrophy.so")]
    for relative in (
        "share/applications/io.github.stevenjwheeler.Trophy.desktop",
        f"share/icons/hicolor/scalable/apps/{app_name}.svg",
        f"share/licenses/{app_name}/default-app-icons/LICENSE.md",
        f"share/licenses/{app_name}/default-app-icons/README.md",
    ):
        required(prefix, relative)
    metainfo = required(prefix, "share/metainfo/io.github.stevenjwheeler.Trophy.metainfo.xml")
    launchables = ET.parse(metainfo).getroot().findall("launchable")
    expected_launchable = "io.github.stevenjwheeler.Trophy.desktop"
    if not any(item.get("type") == "desktop-id" and item.text == expected_launchable
               for item in launchables):
        raise RuntimeError(f"AppStream launchable must name {expected_launchable}")
    dynamic = command(["readelf", "-d", str(binary)])
    paths = re.findall(r"\((?:RUNPATH|RPATH)\).*?\[(.*?)\]", dynamic)
    expected = {f"$ORIGIN/../{libdir}" for libdir in libdirs}
    if len(paths) != 1 or paths[0] not in expected:
        raise RuntimeError(f"Expected only relocatable RUNPATH {sorted(expected)}, got {paths}")
    for elf in elfs:
        output = command(["ldd", str(elf)])
        if "not found" in output:
            raise RuntimeError(f"Missing dependencies for {elf}: {output}")
        if elf == binary:
            match = re.search(r"libTrophy\.so => (.+?) \(", output)
            if not match or Path(match[1]).resolve() != libraries[0].resolve():
                raise RuntimeError("Executable does not resolve prefix-local libTrophy.so")
    return prefix


def extract_archive(archive, destination):
    # Refuse traversal, escaping links, devices and oversized archives before
    # writing anything. Python's data filter is required (3.12+ or backport).
    if not hasattr(tarfile, "data_filter"):
        raise RuntimeError("Archive inspection requires Python tarfile.data_filter")
    suffixes = archive.suffixes
    if suffixes[-2:] == [".tar", ".xz"]:
        mode = "r:xz"
    elif suffixes[-2:] == [".tar", ".zst"]:
        mode = "r:zst"
    else:
        raise RuntimeError(f"Unsupported package archive: {archive.name}")
    with tarfile.open(archive, mode) as stream:
        members = stream.getmembers()
        if len(members) > 100000 or sum(member.size for member in members) > 8 * 1024**3:
            raise RuntimeError("Archive exceeds smoke-test extraction budget")
        for member in members:
            if member.name.startswith("/") or ".." in Path(member.name).parts:
                raise RuntimeError(f"Unsafe archive path: {member.name}")
            tarfile.data_filter(member, str(destination))
        stream.extractall(destination, members=members, filter="data")


def verify(root, log, *, expect_arch_autostart=False):
    # An installed Arch prefix can also contain the racing game's bin/trophy.
    application_name = "trophy-recorder" if expect_arch_autostart else None
    prefix = check_tree(root, application_name=application_name)
    # Native prefixes link the host's Qt/FFmpeg by design.
    smoke(find_binary(prefix, application_name), log, expect_bundled_runtime=False,
          expect_arch_autostart=expect_arch_autostart)
    print(f"Native payload/linkage/startup passed: {prefix}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=Path, help="extracted prefix/DESTDIR or trusted .tar.xz/.pkg.tar.zst")
    parser.add_argument("--log", type=Path, default=Path("native-smoke.log"))
    args = parser.parse_args()
    try:
        if args.package.is_dir():
            verify(args.package.absolute(), args.log.resolve())
        else:
            temp_root = "/tmp/opencode" if Path("/tmp/opencode").is_dir() else None
            # A spaced extraction path exercises relocation rather than only
            # the build's original prefix; keep extraction alive through smoke.
            with tempfile.TemporaryDirectory(prefix="trophy native package ", dir=temp_root) as directory:
                root = Path(directory)
                extract_archive(args.package, root)
                verify(root, args.log.resolve())
    except (OSError, ValueError, RuntimeError, tarfile.TarError, ET.ParseError,
            subprocess.TimeoutExpired) as error:
        parser.exit(1, f"Native smoke failed: {error}; log: {args.log}\n")
