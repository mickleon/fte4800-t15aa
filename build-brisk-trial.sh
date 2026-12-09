#!/bin/bash
# Build the RAM-only BRISK comparison. Do not install a matcher or a driver.
set -euo pipefail
if ((EUID == 0)); then
    printf '%s\n' 'Build as your normal user, not with sudo.' >&2
    exit 2
fi
dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
work=$dir/.work
src=$work/brisk-source
commit=55645ee1d8165d694648f6b0994cebc3d2144913
mkdir -p -- "$work"
if [[ ! -d $src/.git ]]; then
    git init -q "$src"
fi
if ! git -C "$src" cat-file -e "$commit^{commit}" 2>/dev/null; then
    git -C "$src" fetch --depth 1 https://github.com/SamSeven777/libfprint-fte3600.git "$commit"
fi
# Compile only the committed source, not unrelated worktree edits. Archive keeps license notices.
archive=$(mktemp -d "$work/brisk-build.XXXXXX")
trap 'rm -rf -- "$archive"' EXIT
git -C "$src" archive "$commit" COPYING libfprint/drivers/fte3600 libfprint/matchers/brisk tests/test-brisk-core.c |
    tar -xf - -C "$archive"
fte=$archive/libfprint/drivers/fte3600
sam=$fte/sam7-brisk/libfprint
sources=("$fte/auth.c" "$fte/auth_profiles.c" "$sam/drivers/fte3600-brisk.c" "$sam/matchers/brisk/brisk.c")
read -ra glib_cflags <<< "$(pkg-config --cflags glib-2.0)"
read -ra glib_libs <<< "$(pkg-config --libs glib-2.0)"
common=(-std=gnu11 -O2 -Wall -Wextra -Werror -fno-fast-math -ffp-contract=off
        -fexcess-precision=standard -frounding-math "${glib_cflags[@]}")
opts=(-DFTE3600_ENABLE_PERSONAL_AUTH=1 -I"$fte/include" -I"$sam/drivers")
cc=${CC:-cc}

"$cc" "${common[@]}" "$archive/tests/test-brisk-core.c" "$archive/libfprint/matchers/brisk/brisk.c" \
    -o "$archive/test-brisk-core" "${glib_libs[@]}" -lm
"$archive/test-brisk-core"
"$cc" "${common[@]}" "${opts[@]}" -Wno-missing-field-initializers "$fte/test_auth.c" "${sources[@]}" \
    -o "$archive/test-auth" "${glib_libs[@]}" -lm
"$archive/test-auth"
"$cc" "${common[@]}" "${opts[@]}" -DWITH_BRISK_TRIAL \
    "$dir/identity-probe.c" "$dir/brisk-trial.c" "${sources[@]}" \
    -o "$archive/fte4800-brisk-trial" "${glib_libs[@]}" -lm
mv -f -- "$archive/fte4800-brisk-trial" "$work/fte4800-brisk-trial"
printf '\nReady: %s/fte4800-brisk-trial\n' "$work"
