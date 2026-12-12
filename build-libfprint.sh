#!/bin/bash
# Build a private, non-installed libfprint for hands-on diagnostics.
set -euo pipefail
if ((EUID == 0)); then
    printf '%s\n' 'Build as your normal user, not with sudo.' >&2
    exit 2
fi
dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
work=$dir/.work
src=$work/libfprint-src
build=$work/libfprint-build
driver=fte4800_t15aa
if [[ ${1-} == --brisk && $# == 1 ]]; then
    build=$work/libfprint-brisk-build
    driver=fte4800_t15aa_brisk
elif [[ $# != 0 ]]; then
    printf '%s\n' 'Usage: bash build-libfprint.sh [--brisk]' >&2
    exit 2
fi
commit=80a4b5ec612892c5c056c48dddaa561452cf37ec

mkdir -p -- "$work"
if [[ ! -d $src/.git ]]; then
    git -c advice.detachedHead=false clone --depth 1 --branch v1.94.100 \
        https://gitlab.freedesktop.org/libfprint/libfprint.git "$src"
fi
if [[ $(git -C "$src" rev-parse HEAD) != "$commit" ]]; then
    printf 'Unexpected base revision in %s.\n' "$src" >&2
    exit 2
fi
if ! git -C "$src" apply --reverse --check "$dir/libfprint/integration.patch" 2>/dev/null; then
    git -C "$src" apply "$dir/libfprint/integration.patch"
fi
cp -- "$dir/libfprint/"{fte4800_t15aa.c,fte4800_t15aa_brisk.c,fte4800_t15aa_vendor.c,fte4800-wire.c,fte4800-wire.h,fte4800-enroll-seed.h,test-enroll-seed.c} \
    "$dir/"{touch-gate.h,vendor-protocol.h} "$src/libfprint/drivers/"
cp -- "$dir/libfprint/quality-test.c" "$src/examples/fte4800-quality-test.c"

if [[ $driver == fte4800_t15aa_brisk ]]; then
    brisk_rev=55645ee1d8165d694648f6b0994cebc3d2144913
    cache=$work/brisk-source
    vendor=$src/libfprint/drivers/fte4800-brisk-upstream
    if ! git -C "$cache" cat-file -e "$brisk_rev^{commit}" 2>/dev/null; then
        bash "$dir/build-brisk-trial.sh"
    fi
    mkdir -p -- "$vendor"
    git -C "$cache" archive "$brisk_rev" COPYING libfprint/drivers/fte3600 |
        tar -xf - -C "$vendor"
fi

options=(-Ddrivers="$driver" -Dintrospection=false -Ddoc=false
         -Dinstalled-tests=false -Dudev_rules=disabled -Dudev_hwdb=disabled)
if [[ -f $build/meson-private/coredata.dat ]]; then
    meson setup --reconfigure "$build" "$src" "${options[@]}"
else
    meson setup "$build" "$src" "${options[@]}"
fi
meson compile -C "$build" fte4800-quality-test
printf '\nReady: %s/fte4800-quality-test\n' "$build"
