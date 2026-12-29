#!/bin/bash
# Build in a clean Arch container as an unprivileged user.
# Mount the checkout read-only, a fresh writable /work, and a shared /dist.
set -euo pipefail
: "${VERSION:?set the intended artifact version}"
mode=${1:-nocheck}
ver="$(tr -d '[:space:]' < /source/VERSION)"
export HOME=/work/home LANG=C.UTF-8
mkdir -p "$HOME" /work/pkg

variant=trophy-recorder
flags=()
case "$mode" in
    check) ;;
    nocheck) flags+=(--nocheck) ;;
    binary) variant=trophy-recorder-bin ;;
    *) echo "Unknown Arch build mode: $mode" >&2; exit 2 ;;
esac

cd /work/pkg
cp "/source/packaging/arch/$variant/"{PKGBUILD,.SRCINFO} .
makepkg --printsrcinfo | diff - .SRCINFO
release_artifact="/dist/Trophy-$VERSION-x86_64.pkg.tar.zst"

if [[ "$mode" == binary ]]; then
    archive="Trophy-$ver-x86_64.pkg.tar.zst"
    staged_source='"$_archive"'
    cp "$release_artifact" "$archive"
else
    archive="Trophy-$ver.tar.gz"
    staged_source='"Trophy-$pkgver.tar.gz"'
    # Stage the checkout under the release tarball's expected directory.
    stage="/work/stage/Trophy-$ver"
    mkdir -p "$stage"
    tar -C /source --exclude=.git --exclude=build --exclude=AppDir --exclude=dist \
        --exclude='*.AppImage' --exclude='*.pkg.tar.*' --exclude='__pycache__' \
        --exclude='*.log' --exclude='.qmlls.ini' --exclude='*.qmlc' \
        --exclude='.qtcreator' -cf - . | tar -C "$stage" -xf -
    tar -czf "$archive" -C /work/stage "Trophy-$ver"
fi
digest="$(sha256sum "$archive")"
# Only the disposable PKGBUILD points to CI inputs. makepkg still verifies SHA-256.
sed -i \
    -e "s/^pkgver=.*/pkgver=$ver/" \
    -e "s/^source=.*/source=($staged_source)/" \
    -e "s/^sha256sums=.*/sha256sums=('${digest%% *}')/" \
    PKGBUILD

time makepkg --noconfirm --log "${flags[@]}"
makepkg --packagelist | sed -n '1p' > /work/package-path
case "$mode" in
    check)
        grep -Fx 'BUILD_TESTING:BOOL=ON' src/build/CMakeCache.txt
        test -f src/build/CTestTestfile.cmake
        ;;
    nocheck)
        grep -Fx 'BUILD_TESTING:BOOL=OFF' src/build/CMakeCache.txt
        test ! -e src/build/CTestTestfile.cmake
        install -m644 "$(cat /work/package-path)" "$release_artifact"
        ;;
esac

if [[ "$mode" == binary ]]; then
    mkdir /work/racing
    cd /work/racing
    cp /source/tests/fixtures/arch-racing-package/PKGBUILD .
    makepkg --noconfirm
fi
