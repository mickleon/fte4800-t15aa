#!/bin/bash
# SPDX-License-Identifier: LGPL-2.1-or-later
# Run only after privilege drop; expose exactly the worker, DLL and C runtime.
set -euo pipefail
[[ $EUID != 0 ]] || { printf '%s\n' 'Refusing to run the DLL worker as root.' >&2; exit 2; }
[[ $# == 0 || ( $# == 1 && $1 == --check ) ]] || exit 2
export PATH=/usr/bin:/bin
umask 077
ulimit -c 0
dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
data=$dir/.work/vendor-trial
[[ -x $data/worker && -r $data/ftWbioEngineAdapter.dll ]] || {
    printf '%s\n' 'Run bash build-vendor-trial.sh first.' >&2
    exit 2
}
read -r digest _ < <(sha256sum -- "$data/ftWbioEngineAdapter.dll")
[[ $digest == 2af887cb0925a29757b9f217f656a9963246ba7770dcc4c68e689ccc6505f06b ]] || {
    printf '%s\n' 'FocalTech DLL checksum mismatch.' >&2
    exit 2
}
exec /usr/bin/bwrap --unshare-all --unshare-user --disable-userns --cap-drop ALL \
    --clearenv --die-with-parent --new-session --chdir / \
    --ro-bind /usr/lib64/ld-linux-x86-64.so.2 /lib64/ld-linux-x86-64.so.2 \
    --ro-bind /usr/lib64/libc.so.6 /lib64/libc.so.6 \
    --ro-bind "$data/worker" /app/worker \
    --ro-bind "$data/ftWbioEngineAdapter.dll" /app/engine.dll \
    --remount-ro / -- /app/worker "$@"
