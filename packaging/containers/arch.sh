#!/bin/bash
# Clean Arch package build from the checkout. Runs as the unprivileged
# builder user the image provides (makepkg refuses root); dependencies are
# preinstalled in the image layers, and makepkg still verifies the declared
# depends/makedepends/checkdepends are present. The source mount stays
# read-only and all outputs stay in /work and /dist, which the caller makes
# writable.
set -euo pipefail
: "${VERSION:?set the intended artifact version}"
ver="$(tr -d '[:space:]' < /source/VERSION)"
export HOME=/work/home LANG=C.UTF-8
mkdir -p "$HOME" /dist /work/pkg /work/stage/src

# Stage the checkout as the upstream Trophy-<ver> tree the PKGBUILD expects.
# PR versions differ from the released pkgver, so the PKGBUILD is rewritten
# to build this exact tree (with integrity checking skipped for the local
# tarball); the committed PKGBUILD itself is validated untouched by the
# .SRCINFO comparison below and by local clean builds.
mkdir -p "/work/stage/src/Trophy-$ver"
tar -C /source --exclude=.git --exclude=build --exclude=AppDir --exclude=dist \
    --exclude='*.AppImage' --exclude='*.pkg.tar.*' --exclude='__pycache__' \
    --exclude='*.log' --exclude='.qmlls.ini' --exclude='*.qmlc' \
    --exclude='.qtcreator' \
    -cf - . | tar -C "/work/stage/src/Trophy-$ver" -xf -
tar -czf "/work/pkg/Trophy-$ver.tar.gz" -C /work/stage/src "Trophy-$ver"
cp /source/packaging/arch/trophy-recorder/PKGBUILD \
   /source/packaging/arch/trophy-recorder/.SRCINFO /work/pkg/

cd /work/pkg
makepkg --printsrcinfo | diff - .SRCINFO
committed_pkgver="$(sed -n 's/^pkgver=//p' PKGBUILD | head -n 1)"
if [[ "$committed_pkgver" != "$ver" ]]; then
    echo "WARNING: committed PKGBUILD pkgver=$committed_pkgver differs from VERSION=$ver;" >&2
    echo "         expected between releases; the release must sync pkgver, sha256sums and .SRCINFO." >&2
fi
sed -i \
    -e "s/^pkgver=.*/pkgver=$ver/" \
    -e "s|^source=.*|source=(\"Trophy-\$pkgver.tar.gz\")|" \
    -e "s/^sha256sums=.*/sha256sums=('SKIP')/" \
    -e "s/-DBUILD_TESTING=ON/-DBUILD_TESTING=OFF/" \
    PKGBUILD

# No check() here: like the DEB/RPM jobs, CI reuses the dedicated test job's
# suite verdict and verifies this package by building it against Arch
# libraries plus the payload smoke below. The committed PKGBUILD keeps
# BUILD_TESTING=ON and check() for local/AUR builders.
makepkg -f --noconfirm --nocheck

packages=()
for package in /work/pkg/*.pkg.tar.zst; do
    case "$package" in
        *-debug-*) ;; # the automatic -debug split is not the release asset
        *) packages+=("$package") ;;
    esac
done
test "${#packages[@]}" -eq 1
namcap /work/pkg/PKGBUILD "${packages[0]}" \
    > /work/namcap.log 2>&1 || true
cat /work/namcap.log
if grep -q '^E:' /work/namcap.log; then
    echo 'ERROR: namcap reported errors' >&2
    exit 1
fi

# Smoke the exact package payload (linkage + isolated startup/shutdown).
python3 /source/packaging/smoke_native.py "${packages[0]}" --log /work/arch-startup.log
install -m644 "${packages[0]}" "/dist/Trophy-${VERSION}-x86_64.pkg.tar.zst"
