#!/bin/bash
# SPDX-License-Identifier: LGPL-2.1-or-later
# Build a separate, non-installed FocalTech matcher test. No root required.
set -euo pipefail
[[ $EUID != 0 && $# == 0 ]] || { printf '%s\n' 'Run bash build-vendor-trial.sh without sudo.' >&2; exit 2; }
[[ $(uname -m) == x86_64 ]] || { printf '%s\n' 'This DLL and bridge require x86_64.' >&2; exit 2; }
umask 077
for cmd in git curl cabextract cc bwrap sha256sum timeout; do
    command -v "$cmd" >/dev/null || { printf 'Missing tool: %s\n' "$cmd" >&2; exit 2; }
done
dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
work=$dir/.work
out=$work/vendor-trial
cache=$work/vendor-bridge-source
rev=fda69b646236bea9d2a798bca99e1c8b960e9c14
url=https://catalog.s.download.windowsupdate.com/d/msdownload/update/driver/drvs/2023/03/e09de0fb-1dd7-4921-8b47-d78ddee90e1d_fb450d406219a3326ab0703613361b35506a559c.cab
cab_sha=fd589acfa49cca3a1fde87190e9f84ebfb62dee7ecd282007a1b4b6bbd0a3faf
dll_sha=2af887cb0925a29757b9f217f656a9963246ba7770dcc4c68e689ccc6505f06b
mkdir -p -- "$out"
stage=$(mktemp -d "$work/vendor-build.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
if [[ ! -d $cache/.git ]]; then
    git init -q "$cache"
fi
if ! git -C "$cache" cat-file -e "$rev^{commit}" 2>/dev/null; then
    git -C "$cache" fetch --depth 1 https://github.com/1bharath-yadav/focaltech-fte4800-linux-driver.git "$rev"
fi
git -C "$cache" archive "$rev" LICENSES/LGPL-2.1-or-later.txt libfprint/drivers/vendor-engine.c libfprint/drivers/vendor-engine.h |
    tar -xf - -C "$stage"
GIT_CEILING_DIRECTORIES="$work" git -C "$stage" apply "$dir/vendor-bridge.patch"

if ! (cd "$out"; printf '%s  %s\n' "$dll_sha" ftWbioEngineAdapter.dll | sha256sum -c --status) 2>/dev/null; then
    curl --proto '=https' --tlsv1.2 --fail --silent --show-error --max-time 60 "$url" -o "$stage/driver.cab"
    printf '%s  %s\n' "$cab_sha" "$stage/driver.cab" | sha256sum -c
    cabextract -q -s -p -F ftWbioEngineAdapter.dll "$stage/driver.cab" > "$stage/ftWbioEngineAdapter.dll"
    printf '%s  %s\n' "$dll_sha" "$stage/ftWbioEngineAdapter.dll" | sha256sum -c
    install -m0600 "$stage/ftWbioEngineAdapter.dll" "$out/ftWbioEngineAdapter.dll"
fi

cc=${CC:-cc}
bridge=$stage/libfprint/drivers
"$cc" -std=gnu11 -O2 -fno-strict-aliasing -pthread -I"$bridge" \
    "$dir/vendor-worker.c" "$bridge/vendor-engine.c" -o "$stage/worker"
"$cc" -std=gnu11 -O2 -Wall -Wextra -Werror -DWITH_VENDOR_TRIAL \
    "$dir/identity-probe.c" "$dir/vendor-trial.c" -o "$stage/capture"
install -m0600 "$stage/LICENSES/LGPL-2.1-or-later.txt" "$out/BRIDGE-COPYING"
install -m0700 "$stage/worker" "$stage/capture" "$out/"
# Startup self-test: load only, in the unprivileged sandbox, with no sensor data.
if ! timeout 12s bash "$dir/vendor-sandbox.sh" --check > "$stage/self-test.log" 2>&1; then
    tail -15 "$stage/self-test.log" >&2
    exit 2
fi
printf '\nFocalTech engine initialized in the sandbox. No samples processed.\n'
printf 'Ready: sudo bash probe.sh --vendor-test (with system integration disabled)\n'
