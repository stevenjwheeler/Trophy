"""Apply validated release recipes to the two existing AUR repositories."""

import argparse
from collections import defaultdict
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


PACKAGES = ("trophy-recorder", "trophy-recorder-bin")
FILES = ("PKGBUILD", ".SRCINFO")


def git(cwd, *args):
    return subprocess.run(["git", *args], cwd=cwd, text=True, check=True, timeout=120)


def recipe_version(folder, name):
    fields = defaultdict(list)
    for line in (folder / ".SRCINFO").read_text().splitlines():
        key, separator, value = line.strip().partition(" = ")
        if separator:
            fields[key].append(value)
    if fields["pkgbase"] != [name] or fields["pkgname"] != [name]:
        raise ValueError(f"Unexpected package identity in {folder / '.SRCINFO'}")
    if len(fields["pkgver"]) != 1 or len(fields["pkgrel"]) != 1:
        raise ValueError(f"Missing or ambiguous package version in {folder / '.SRCINFO'}")
    if fields["epoch"]:
        raise ValueError(f"Refusing to change the package epoch for {name}")
    version, revision = fields["pkgver"][0], fields["pkgrel"][0]
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version) or not re.fullmatch(r"[0-9]+(?:\.[0-9]+)?", revision):
        raise ValueError(f"Unsupported package version for {name}: {version}-{revision}")
    return tuple(map(int, version.split("."))), tuple(map(int, revision.split(".")))


def publish_recipes(tag, recipes, remotes, author_name, author_email):
    match = re.fullmatch(r"v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)", tag)
    if not match or not author_name.strip() or not author_email.strip():
        raise ValueError("Publication requires a stable tag and a configured AUR commit author")
    expected = tuple(map(int, match.groups())), (1,)

    with tempfile.TemporaryDirectory(prefix="trophy-aur-publish-") as directory:
        root = Path(directory)
        pending = []
        for name in PACKAGES:
            recipe = recipes / name
            if any((recipe / file).is_symlink() or not (recipe / file).is_file() for file in FILES):
                raise ValueError(f"Missing regular recipe files for {name}")
            if recipe_version(recipe, name) != expected:
                raise ValueError(f"Validated recipe version does not match {tag} for {name}")
            git(root, "clone", "--branch", "master", "--single-branch", "--", remotes[name], name)
            checkout = root / name
            for file in FILES:
                if (checkout / file).is_symlink() or not (checkout / file).is_file():
                    raise ValueError(f"{name} needs an existing regular {file} on AUR master")
            previous = recipe_version(checkout, name)
            same = all((recipe / file).read_bytes() == (checkout / file).read_bytes() for file in FILES)
            if same:
                print(f"{name} already matches {tag}.", flush=True)
                continue
            if previous >= expected:
                raise ValueError(f"Refusing to overwrite or downgrade an existing version of {name}")
            for file in FILES:
                shutil.copyfile(recipe / file, checkout / file)
            git(checkout, "add", "--", *FILES)
            git(checkout, "-c", f"user.name={author_name}", "-c", f"user.email={author_email}",
                "commit", "--no-gpg-sign", "-m", f"Update to Trophy {tag}")
            pending.append(name)

        # Both destinations must pass preflight before the first write. Separate
        # AUR repositories cannot share a transaction. A retry skips an applied
        # recipe and uses a normal fast-forward push for the remaining one.
        for name in pending:
            print(f"Publishing {name} at {tag}...", flush=True)
            git(root / name, "push", "origin", "HEAD:refs/heads/master")
            print(f"Published {name} at {tag}.", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tag")
    parser.add_argument("recipes", type=Path)
    args = parser.parse_args()
    try:
        publish_recipes(args.tag, args.recipes,
                        {name: f"ssh://aur@aur.archlinux.org/{name}.git" for name in PACKAGES},
                        os.environ.get("AUR_GIT_NAME", ""), os.environ.get("AUR_GIT_EMAIL", ""))
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        parser.exit(1, f"AUR publication failed: {error}\n")
