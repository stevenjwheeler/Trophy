"""Generate both AUR recipes from a published official release, without publishing them."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
from urllib.request import urlopen

REPO = "stevenjwheeler/Trophy"
RECIPES = Path(__file__).resolve().parent


def command(*args, cwd=None):
    return subprocess.check_output(args, cwd=cwd, text=True, timeout=180)


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def release_asset(assets, name):
    matches = [asset for asset in assets if asset["name"] == name]
    if (len(matches) != 1 or matches[0]["state"] != "uploaded"
            or not re.fullmatch(r"sha256:[0-9a-f]{64}", matches[0].get("digest") or "")):
        raise ValueError(f"Missing uploaded release asset or SHA-256: {name}")
    return matches[0]["digest"].split(":")[1]


def verify_manifest(manifest, asset_name, digest):
    entries = {}
    for line in manifest.read_text().splitlines():
        match = re.fullmatch(r"([0-9a-fA-F]{64})  ([^/]+)", line)
        if not match or match[2] in entries:
            raise ValueError("Invalid or duplicate entry in release SHA256SUMS")
        entries[match[2]] = match[1].lower()
    if entries.get(asset_name) != digest:
        raise ValueError(f"Release SHA256SUMS does not match {asset_name}")


def prepare_release(tag, output):
    if not re.fullmatch(r"v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)", tag):
        raise ValueError("Expected a stable vX.Y.Z release tag")
    if output.exists():
        raise ValueError(f"Output directory already exists: {output}")

    release = json.loads(command("gh", "release", "view", tag, "--repo", REPO,
                                 "--json", "tagName,isDraft,isPrerelease,assets"))
    if release["tagName"] != tag or release["isDraft"] or release["isPrerelease"]:
        raise ValueError("Expected the requested published stable Trophy release")

    version = tag[1:]
    asset_name = f"Trophy-{version}-x86_64.pkg.tar.zst"
    digests = {name: release_asset(release["assets"], name)
               for name in (asset_name, "SHA256SUMS")}

    with tempfile.TemporaryDirectory(prefix="trophy-aur-release-") as directory:
        staging = Path(directory)
        archive = staging / f"trophy-recorder-{version}.tar.gz"
        native = staging / asset_name
        # Hash the exact URL the source PKGBUILD downloads.
        with urlopen(f"https://github.com/{REPO}/archive/refs/tags/{tag}.tar.gz",
                     timeout=60) as response, archive.open("wb") as stream:
            shutil.copyfileobj(response, stream)
        for name, digest in digests.items():
            command("gh", "release", "download", tag, "--repo", REPO, "--pattern", name,
                    "--output", str(staging / name))
            if sha256(staging / name) != digest:
                raise ValueError(f"Official SHA-256 mismatch for {name}")
        native_digest = digests[asset_name]
        verify_manifest(staging / "SHA256SUMS", asset_name, native_digest)
        metadata = command("bsdtar", "-xOf", str(native), ".PKGINFO").splitlines()
        if ("pkgname = trophy-recorder" not in metadata or "arch = x86_64" not in metadata
                or not any(re.fullmatch(rf"pkgver = {re.escape(version)}-\d+(\.\d+)?", line)
                           for line in metadata)):
            raise ValueError(f"Unexpected pacman metadata in {asset_name}")

        recipes = {}
        source_url = f'"$pkgname-$pkgver.tar.gz::https://github.com/{REPO}/archive/refs/tags/v$pkgver.tar.gz"'
        binary_url = f'"$_archive::https://github.com/{REPO}/releases/download/v$pkgver/$_archive"'
        for variant, source, digest in (("trophy-recorder", source_url, sha256(archive)),
                                        ("trophy-recorder-bin", binary_url, native_digest)):
            recipe = (RECIPES / variant / "PKGBUILD").read_text()
            for field, value in (("pkgver", version), ("pkgrel", "1"),
                                 ("source", f"({source})"), ("sha256sums", f"('{digest}')")):
                recipe, count = re.subn(rf"^{field}=.*$", lambda _: f"{field}={value}",
                                        recipe, flags=re.MULTILINE)
                if count != 1:
                    raise ValueError(f"Expected exactly one {field} assignment in {variant}")
            if variant == "trophy-recorder-bin":
                recipe = re.sub(r"^# Publication pending[^\n]*\n# CI fills[^\n]*\n", "", recipe,
                                flags=re.MULTILINE)
            destination = staging / variant
            destination.mkdir()
            (destination / "PKGBUILD").write_text(recipe)
            srcinfo = command("makepkg", "--printsrcinfo", cwd=destination)
            recipes[variant] = (recipe, srcinfo)

        output.mkdir()
        (output / "release.json").write_text(json.dumps({"tag": tag, "digests": digests}, indent=2) + "\n")
        for variant, (recipe, srcinfo) in recipes.items():
            destination = output / variant
            destination.mkdir()
            (destination / "PKGBUILD").write_text(recipe)
            (destination / ".SRCINFO").write_text(srcinfo)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tag")
    parser.add_argument("output", type=Path, help="new directory for the generated AUR recipes")
    args = parser.parse_args()
    try:
        prepare_release(args.tag, args.output)
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        parser.exit(1, f"AUR release preparation failed: {error}\n")
