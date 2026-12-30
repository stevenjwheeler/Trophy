"""Validate native Arch packages and test pacman transactions in a disposable container."""

import argparse
from collections import defaultdict
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tarfile
import tempfile

from smoke_native import extract_archive, verify
from test_native_install import require_container

SOURCE = "trophy-recorder"
BINARY = "trophy-recorder-bin"
DESKTOP_ID = "io.github.stevenjwheeler.Trophy"
EXECUTABLE = Path("/usr/bin/trophy-recorder")


def read_package(path):
    metadata = defaultdict(list)
    payload = {}
    with tarfile.open(path, "r:zst") as archive:
        for member in archive:
            name = member.name
            if name == ".PKGINFO":
                for line in archive.extractfile(member).read().decode().splitlines():
                    key, separator, value = line.partition(" = ")
                    if separator:
                        metadata[key].append(value)
            elif name in {".BUILDINFO", ".MTREE"}:
                continue
            elif name == "usr" or name.startswith("usr/"):
                if name in payload or ".." in Path(name).parts:
                    raise RuntimeError(f"Invalid package path: {name}")
                content = member.linkname
                if member.isfile():
                    with archive.extractfile(member) as stream:
                        content = hashlib.file_digest(stream, "sha256").hexdigest()
                payload[name] = (member.type, member.mode, member.uid, member.gid, content)
            else:
                raise RuntimeError(f"Unexpected package entry: {name}")
    if not payload:
        raise RuntimeError(f"Missing installed payload: {path}")
    return metadata, payload


def check_packages(checked, source, binary, *, official_archive=False):
    checked_meta, checked_payload = read_package(checked)
    source_meta, source_payload = read_package(source)
    binary_meta, binary_payload = read_package(binary)
    for metadata, name in ((checked_meta, SOURCE), (source_meta, SOURCE), (binary_meta, BINARY)):
        if metadata["pkgname"] != [name] or metadata["arch"] != ["x86_64"]:
            raise RuntimeError(f"Expected x86_64 package {name}")
        for key in ("depend", "optdepend", "license", "url"):
            if sorted(metadata[key]) != sorted(source_meta[key]):
                raise RuntimeError(f"{name} has different {key} metadata from {SOURCE}")
    if binary_meta["makedepend"] or binary_meta["checkdepend"]:
        raise RuntimeError("Binary repackaging requires build or test dependencies")
    version = source_meta["pkgver"][0].rsplit("-", 1)[0]
    if official_archive:
        if (checked_meta["pkgver"][0].rsplit("-", 1)[0] != version
                or checked_meta["pkgver"] != binary_meta["pkgver"]):
            raise RuntimeError("Official archive and AUR packages have incompatible versions")
    elif checked_meta["pkgver"] != source_meta["pkgver"]:
        raise RuntimeError("Checked and unchecked packages have different versions")
    if (binary_meta["pkgver"][0].rsplit("-", 1)[0] != version
            or binary_meta["provides"] != [f"{SOURCE}={version}"]
            or binary_meta["conflict"] != [SOURCE]):
        raise RuntimeError("Invalid binary variant version, provides or conflicts")

    if source_payload != binary_payload:
        raise RuntimeError("Binary package changed the upstream native payload")
    if checked_payload.keys() != source_payload.keys():
        raise RuntimeError("Checks changed the installed paths")
    differences = [name for name in checked_payload if checked_payload[name] != source_payload[name]]
    elf_paths = {"usr/bin/trophy-recorder", "usr/lib/libTrophy.so"}
    if (set(differences) - elf_paths
            or any(checked_payload[name][:-1] != source_payload[name][:-1] for name in differences)):
        raise RuntimeError(f"Unexpected checked versus unchecked payload differences: {differences}")
    return source_payload, differences


def test_variants(checked, source, binary, racing, logs):
    require_container()
    logs.mkdir(parents=True, exist_ok=True)
    payload, checked_differences = check_packages(checked, source, binary)
    paths = [Path("/") / name for name, info in payload.items() if info[0] != tarfile.DIRTYPE]

    def run(step, *command, input_text=None, check=True):
        result = subprocess.run(command, input=input_text, text=True, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=600)
        (logs / f"{step}.log").write_text(result.stdout)
        if check:
            result.check_returncode()
        return result

    def check_absent(step, *names):
        # A named pacman -Q query can resolve a virtual provide. Compare exact
        # names from the local database so the binary variant cannot mask this.
        installed = run(step, "pacman", "-Qq").stdout.splitlines()
        if present := set(names).intersection(installed):
            raise RuntimeError(f"Unexpected installed packages: {sorted(present)}")

    check_absent("initial-installed", SOURCE, BINARY, "trophy")

    def install(step, package, *, switch=False):
        # A switch prompts for explicit consent to remove the conflicting variant.
        if switch:
            run(step, "pacman", "-U", str(package), input_text="y\ny\n")
        else:
            run(step, "pacman", "-U", "--noconfirm", str(package))

    def owned_executable(step, path, expected):
        if run(step, "pacman", "-Qqo", str(path)).stdout.strip() != expected:
            raise RuntimeError(f"Incorrect package owner for {path}")

    def check_integrity(step, name):
        audit = run(step, "pacman", "-Qkk", name)
        if "0 altered files" not in audit.stdout:
            raise RuntimeError(f"Package integrity check failed for {name}")

    def check_install(step, name):
        owned_executable(f"{step}-owner", EXECUTABLE, name)
        owned_executable(f"{step}-racing-owner", Path("/usr/bin/trophy"), "trophy")
        check_integrity(f"{step}-integrity", name)

    def smoke_install(step):
        desktop = Path(f"/usr/share/applications/{DESKTOP_ID}.desktop")
        fields = desktop.read_text().splitlines()
        if "Exec=trophy-recorder" not in fields or "Icon=trophy-recorder" not in fields:
            raise RuntimeError("Arch desktop launcher must use the recorder executable and icon")
        run(f"{step}-desktop", "desktop-file-validate",
            str(desktop))
        run(f"{step}-appstream", "appstreamcli", "validate", "--no-net",
            f"/usr/share/metainfo/{DESKTOP_ID}.metainfo.xml")
        verify(Path("/usr"), logs / f"{step}-startup.log", expect_arch_autostart=True)

    def remove(step, name):
        run(step, "pacman", "-R", "--noconfirm", name)
        check_absent(f"{step}-packages", SOURCE, BINARY)
        remaining = [str(path) for path in paths if path.exists() or path.is_symlink()]
        if remaining:
            raise RuntimeError(f"Package-owned files remain: {remaining}")

    # Use container-only settings and recordings to check the package manager.
    # Startup separately uses the native smoke harness's isolated profile.
    with tempfile.TemporaryDirectory(prefix="trophy-arch-user-") as directory:
        profile = Path(directory)
        user_files = {profile / ".config/trophy/settings.json": b'{"version": 1}\n',
                      profile / "recordings/sample.mkv": b"fixture recording\n",
                      profile / ".local/share/trophy/index.db": b"fixture library data\n"}
        for path, data in user_files.items():
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)

        def verify_data():
            for path, data in user_files.items():
                if path.read_bytes() != data:
                    raise RuntimeError(f"Package transaction changed {path}")

        install("install-racing-package", racing)
        # Arch container images may omit documentation through pacman's
        # NoExtract setting. Compare the racing package against its baseline.
        baseline = run("initial-racing-integrity", "pacman", "-Qkk", "trophy", check=False)
        for name, package in ((SOURCE, source), (BINARY, binary)):
            install(f"install-{name}", package)
            check_install(f"install-{name}", name)
            smoke_install(name)
            if name == SOURCE:
                with tempfile.TemporaryDirectory(prefix="trophy native package ") as directory:
                    root = Path(directory)
                    extract_archive(source, root)
                    verify(root, logs / "relocated-startup.log")
            lint_inputs = (
                (("checked", checked), ("unchecked", source)) if name == SOURCE
                else (("binary", binary),)
            )
            for label, artifact in lint_inputs:
                lint = run(f"namcap-{label}", "namcap", str(artifact.parent / "PKGBUILD"),
                           str(artifact), check=False)
                if lint.returncode or re.search(r"(?:^|\s)E:", lint.stdout, re.MULTILINE):
                    raise RuntimeError(f"namcap failed for {artifact}")
            verify_data()
            install(f"reinstall-{name}", package)
            check_install(f"reinstall-{name}", name)
            smoke_install(f"reinstall-{name}")
            verify_data()
            remove(f"remove-{name}", name)
            verify_data()

        install("install-source-for-switch", source)
        for name, other, package in ((BINARY, SOURCE, binary), (SOURCE, BINARY, source)):
            step = f"switch-to-{name}"
            install(step, package, switch=True)
            check_absent(f"{step}-packages", other)
            check_install(step, name)
            smoke_install(step)
            verify_data()
        remove("remove-after-switch", SOURCE)
        verify_data()
        owned_executable("final-racing-owner", Path("/usr/bin/trophy"), "trophy")
        final = run("final-racing-integrity", "pacman", "-Qkk", "trophy", check=False)
        if (final.returncode, final.stdout) != (baseline.returncode, baseline.stdout):
            raise RuntimeError("Recorder transactions changed the racing package integrity result")

    report = {"payload_entries": len(payload), "binary_payload_matches_source": True,
              "checked_vs_unchecked_differences": checked_differences,
              "racing_package": racing.name}
    (logs / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("checked", "source", "binary", "racing"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--logs", required=True, type=Path)
    args = parser.parse_args()
    test_variants(args.checked, args.source, args.binary, args.racing, args.logs)
