#!/bin/bash
# Produce a source RPM and an installable ALT test RPM without touching the system.
set -euo pipefail
[[ $EUID != 0 ]] || { printf '%s\n' 'Build as your regular user.' >&2; exit 2; }
if [[ $# != 0 && ( $# != 1 || $1 != --staged-devel ) ]]; then
    printf '%s\n' 'Usage: bash build-alt-rpm.sh [--staged-devel]' >&2
    exit 2
fi
rpm_flags=()
if [[ ${1-} == --staged-devel ]]; then
    # Development headers/libraries must already be available via PKG_CONFIG_PATH.
    pkg-config --exists gusb gudev-1.0 || { printf '%s\n' 'Missing staged GUsb/GUdev development files.' >&2; exit 2; }
    rpm_flags=(--nodeps)
fi
dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
work=$dir/.work
rdir=$work/rpmbuild
pkg=fte4800-t15aa-trial-0.2
lib_rev=80a4b5ec612892c5c056c48dddaa561452cf37ec
brisk_rev=55645ee1d8165d694648f6b0994cebc3d2144913
src=$work/libfprint-src
brisk=$work/brisk-source
dist=$dir/dist
mkdir -p -- "$rdir/SOURCES" "$rdir/RPMS" "$rdir/SRPMS" "$dist"
fetch_rev() {
    local cache=$1 url=$2 rev=$3
    [[ -d $cache/.git ]] || git init -q "$cache"
    if ! git -C "$cache" cat-file -e "$rev^{commit}" 2>/dev/null; then
        git -C "$cache" fetch --depth 1 "$url" "$rev"
    fi
}
fetch_rev "$src" https://gitlab.freedesktop.org/libfprint/libfprint.git "$lib_rev"
if ! git -C "$src" rev-parse --verify HEAD >/dev/null 2>&1; then
    git -C "$src" checkout --detach "$lib_rev"
fi
fetch_rev "$brisk" https://github.com/SamSeven777/libfprint-fte3600.git "$brisk_rev"

stage=$(mktemp -d "$rdir/stage.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
staged=$stage/$pkg
mkdir -p -- "$staged"
git -C "$src" archive "$lib_rev" | tar -xf - -C "$staged"
git -C "$staged" apply "$dir/libfprint/integration.patch"
cp -- "$dir/libfprint/"{fte4800_t15aa.c,fte4800_t15aa_brisk.c,fte4800-wire.c,fte4800-wire.h} \
    "$dir/touch-gate.h" "$staged/libfprint/drivers/"
cp -- "$dir/libfprint/quality-test.c" "$staged/examples/fte4800-quality-test.c"
cp -- "$dir/README.md" "$staged/README-T15AA.md"
mkdir -p -- "$staged/packaging"
cp -- "$dir/packaging/"{fte4800-fprintd-test,fte4800-fprintd-control,bind-spidev,fte4800-t15aa-spidev.service,80-fte4800-t15aa.conf} \
    "$staged/packaging/"
matcher=$staged/libfprint/drivers/fte4800-brisk-upstream
mkdir -p -- "$matcher"
git -C "$brisk" archive "$brisk_rev" COPYING libfprint/drivers/fte3600 | tar -xf - -C "$matcher"

tar --sort=name --owner=0 --group=0 --numeric-owner -C "$stage" -cJf "$rdir/SOURCES/$pkg.tar.xz" "$pkg"
rpmbuild -ba "${rpm_flags[@]}" --define "_topdir $rdir" "$dir/packaging/fte4800-t15aa-trial.spec"
cp -- "$rdir/RPMS/x86_64/$pkg-alt1.x86_64.rpm" "$rdir/SRPMS/$pkg-alt1.src.rpm" "$dist/"
printf '\nRPM: %s/%s-alt1.x86_64.rpm\nSRPM: %s/%s-alt1.src.rpm\n' "$dist" "$pkg" "$dist" "$pkg"
