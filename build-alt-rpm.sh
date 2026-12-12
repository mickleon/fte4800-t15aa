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
release=alt5
lib_rev=80a4b5ec612892c5c056c48dddaa561452cf37ec
brisk_rev=55645ee1d8165d694648f6b0994cebc3d2144913
bridge_rev=fda69b646236bea9d2a798bca99e1c8b960e9c14
src=$work/libfprint-src
brisk=$work/brisk-source
bridge=$work/vendor-bridge-source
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
fetch_rev "$bridge" https://github.com/1bharath-yadav/focaltech-fte4800-linux-driver.git "$bridge_rev"

stage=$(mktemp -d "$rdir/stage.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
staged=$stage/$pkg
mkdir -p -- "$staged"
git -C "$src" archive "$lib_rev" | tar -xf - -C "$staged"
# The archive is not a Git checkout. Do not let Git discover the enclosing
# project checkout and silently skip the patch's paths in this subdirectory.
GIT_CEILING_DIRECTORIES="$stage" git -C "$staged" apply "$dir/libfprint/integration.patch"
cp -- "$dir/libfprint/"{fte4800_t15aa.c,fte4800_t15aa_brisk.c,fte4800_t15aa_vendor.c,fte4800-wire.c,fte4800-wire.h,fte4800-enroll-seed.h,test-enroll-seed.c} \
    "$dir/"{touch-gate.h,vendor-protocol.h} "$staged/libfprint/drivers/"
cp -- "$dir/libfprint/quality-test.c" "$staged/examples/fte4800-quality-test.c"
cp -- "$dir/README.md" "$staged/README-T15AA.md"
mkdir -p -- "$staged/packaging"
cp -- "$dir/packaging/"{fte4800-fprintd-test,fte4800-fprintd-control,bind-spidev,fte4800-t15aa-spidev.service,80-fte4800-t15aa.conf,80-fte4800-t15aa-vendor.conf,fte4800-t15aa-vendor.socket,fte4800-t15aa-vendor@.service} \
    "$staged/packaging/"
# Bundle only the open-source bridge and worker, never the proprietary DLL.
worker=$staged/vendor-worker
mkdir -p -- "$worker"
git -C "$bridge" archive "$bridge_rev" LICENSES/LGPL-2.1-or-later.txt libfprint/drivers/vendor-engine.c libfprint/drivers/vendor-engine.h |
    tar -xf - -C "$worker"
GIT_CEILING_DIRECTORIES="$stage" git -C "$worker" apply "$dir/vendor-bridge.patch"
cp -- "$dir/"{vendor-worker.c,vendor-protocol.h} "$worker/"
matcher=$staged/libfprint/drivers/fte4800-brisk-upstream
mkdir -p -- "$matcher"
git -C "$brisk" archive "$brisk_rev" COPYING libfprint/drivers/fte3600 | tar -xf - -C "$matcher"

tar --sort=name --owner=0 --group=0 --numeric-owner -C "$stage" -cJf "$rdir/SOURCES/$pkg.tar.xz" "$pkg"
rpmbuild -ba "${rpm_flags[@]}" --define "_topdir $rdir" "$dir/packaging/fte4800-t15aa-trial.spec"
cp -- "$rdir/RPMS/x86_64/$pkg-$release.x86_64.rpm" "$rdir/SRPMS/$pkg-$release.src.rpm" "$dist/"
printf '\nRPM: %s/%s-%s.x86_64.rpm\nSRPM: %s/%s-%s.src.rpm\n' "$dist" "$pkg" "$release" "$dist" "$pkg" "$release"
