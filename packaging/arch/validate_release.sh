#!/usr/bin/env bash
# Runs as an unprivileged builder in the Arch release container.
set -euo pipefail
recipes=${1:?expected generated recipe directory}
export LANG=C.UTF-8
declare -A packages
for variant in trophy-recorder trophy-recorder-bin; do
    build_dir="$(mktemp -d)"
    cp "$recipes/$variant/"{PKGBUILD,.SRCINFO} "$build_dir/"
    cd "$build_dir"
    bash -n PKGBUILD
    makepkg --printsrcinfo | diff - .SRCINFO
    makepkg --verifysource
    if [[ "$variant" == trophy-recorder ]]; then
        makepkg --noconfirm --check
        grep -Fx 'BUILD_TESTING:BOOL=ON' src/build/CMakeCache.txt
    else
        makepkg --noconfirm
    fi
    packages[$variant]="$(makepkg --packagelist | sed -n '1p')"
done

# The packaged release bytes are still in the binary recipe's download directory.
version="$(python3 -c 'import json, sys; print(json.load(open(sys.argv[1]))["tag"][1:])' "$recipes/release.json")"
PYTHONPATH=/source/packaging python3 - "${packages[trophy-recorder]}" \
    "$PWD/src/Trophy-$version-x86_64.pkg.tar.zst" "${packages[trophy-recorder-bin]}" <<'PY'
from pathlib import Path
import sys
from test_arch_packages import check_packages

check_packages(*map(Path, sys.argv[1:]), official_archive=True)
print("Both AUR package builds passed, and the binary preserved the official payload.")
PY
