#!/bin/bash
# SPDX-License-Identifier: LGPL-2.1-or-later
# Build a release or install it without a package manager.
set -euo pipefail
export LC_ALL=C
safe_path=/usr/sbin:/usr/bin:/sbin:/bin
if ((EUID == 0)); then export PATH=$safe_path; fi
unset LD_LIBRARY_PATH LD_PRELOAD LD_AUDIT
umask 022

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
work=$here/.work
lib_rev=80a4b5ec612892c5c056c48dddaa561452cf37ec
brisk_rev=55645ee1d8165d694648f6b0994cebc3d2144913
bridge_rev=fda69b646236bea9d2a798bca99e1c8b960e9c14
lib_cache=$work/libfprint-src
brisk_cache=$work/brisk-source
bridge_cache=$work/vendor-bridge-source
dll_sha=2af887cb0925a29757b9f217f656a9963246ba7770dcc4c68e689ccc6505f06b
meson_options=(--buildtype=release -Dintrospection=false -Ddoc=false
               -Dinstalled-tests=false -Dudev_rules=disabled -Dudev_hwdb=disabled)
bundle=fte4800-t15aa-x86_64
archive=$here/dist/$bundle.tar.xz
payload=
prefix=/usr/lib/fte4800-t15aa
unitdir=/usr/local/lib/systemd/system
control=/usr/local/bin/fte4800-fprintd-control
active=/etc/systemd/system/fprintd.service.d/80-fte4800-t15aa.conf
marker=.standalone-install-v1
files=(brisk/libfprint-2.so.2.0.0 vendor/libfprint-2.so.2.0.0 bind-spidev vendor-worker
       fte4800-fprintd-control 80-fte4800-t15aa.conf 80-fte4800-t15aa-vendor.conf
       LIBFPRINT-COPYING BRISK-COPYING VENDOR-BRIDGE-COPYING)
units=(fte4800-t15aa-spidev.service fte4800-t15aa-vendor.socket fte4800-t15aa-vendor@.service)
fail() { printf '%s\n' "$*" >&2; exit 2; }
usage() {
    printf '%s\n' 'Usage:' \
        '  bash install.sh --build               Build the archive from a source checkout (no sudo)' \
        '  bash install.sh --check [archive]     Check compatibility without installing' \
        '  sudo bash install.sh [--install] [archive]  Install the prebuilt files' \
        '  sudo bash install.sh --uninstall      Remove the installed files' \
        '  bash install.sh --fetch-dll [output] Download and verify the optional vendor DLL' \
        'Source checkout diagnostics:' \
        '  bash install.sh --build-libfprint [--brisk]' \
        '  bash install.sh --build-brisk-trial | --build-vendor-trial' \
        '  bash install.sh --probe --check      Inspect the SPI device without changes' \
        '  sudo bash install.sh --probe [mode]  Run an active scanner test'
}

require_source() {
    [[ -f $here/libfprint/integration.patch ]] || fail 'This command requires the source checkout, not the extracted release.'
}
require_builder() {
    [[ $EUID != 0 && $(uname -m) == x86_64 ]] || fail 'Build on x86-64 without sudo.'
    require_source
}
fetch_rev() {
    local cache=$1 url=$2 rev=$3
    if [[ ! -d $cache/.git ]]; then git init -q "$cache"; fi
    if ! git -C "$cache" cat-file -e "$rev^{commit}" 2>/dev/null; then
        git -C "$cache" fetch --depth 1 "$url" "$rev"
    fi
}
fetch_brisk_source() { fetch_rev "$brisk_cache" https://github.com/SamSeven777/libfprint-fte3600.git "$brisk_rev"; }

stage_libfprint() {
    local src=$1 with_brisk=$2 matcher=$1/libfprint/drivers/fte4800-brisk-upstream
    mkdir -p -- "$src"
    fetch_rev "$lib_cache" https://gitlab.freedesktop.org/libfprint/libfprint.git "$lib_rev"
    git -C "$lib_cache" archive "$lib_rev" | tar -xf - -C "$src"
    GIT_CEILING_DIRECTORIES=$(dirname -- "$src") git -C "$src" apply "$here/libfprint/integration.patch"
    cp -- "$here/libfprint/"{fte4800_t15aa.c,fte4800_t15aa_brisk.c,fte4800_t15aa_vendor.c,fte4800-wire.c,fte4800-wire.h,fte4800-enroll-seed.h,test-enroll-seed.c} \
        "$here/"{touch-gate.h,vendor-protocol.h} "$src/libfprint/drivers/"
    cp -- "$here/libfprint/quality-test.c" "$src/examples/fte4800-quality-test.c"
    if [[ $with_brisk == yes ]]; then
        fetch_brisk_source
        mkdir -p -- "$matcher"
        git -C "$brisk_cache" archive "$brisk_rev" COPYING libfprint/drivers/fte3600 | tar -xf - -C "$matcher"
    fi
}

stage_bridge() {
    local bridge=$1
    mkdir -p -- "$bridge"
    fetch_rev "$bridge_cache" https://github.com/1bharath-yadav/focaltech-fte4800-linux-driver.git "$bridge_rev"
    git -C "$bridge_cache" archive "$bridge_rev" LICENSES/LGPL-2.1-or-later.txt libfprint/drivers/vendor-engine.c libfprint/drivers/vendor-engine.h |
        tar -xf - -C "$bridge"
    GIT_CEILING_DIRECTORIES=$(dirname -- "$bridge") git -C "$bridge" apply "$here/vendor-bridge.patch"
}

compile_worker() {
    local bridge=$1 output=$2
    "${CC:-cc}" -std=gnu11 -O2 -fno-strict-aliasing -pthread -I"$bridge/libfprint/drivers" \
        "$here/vendor-worker.c" "$bridge/libfprint/drivers/vendor-engine.c" -o "$output"
}

build_bundle() (
    require_builder
    for tool in git meson ninja pkg-config strip tar xz; do
        command -v "$tool" >/dev/null || fail "Missing build tool: $tool (see README.md)."
    done
    mkdir -p -- "$work" "$here/dist"

    stage=$(mktemp -d "$work/bundle.XXXXXXXX")
    archive_tmp=
    trap 'rm -rf -- "$stage"; if [[ -n $archive_tmp ]]; then rm -f -- "$archive_tmp"; fi' EXIT
    release=$stage/$bundle
    out=$release/payload
    src=$stage/libfprint
    bridge=$stage/bridge
    matcher=$src/libfprint/drivers/fte4800-brisk-upstream
    mkdir -p -- "$out"
    stage_libfprint "$src" yes
    stage_bridge "$bridge"

    meson setup "$stage/brisk" "$src" -Ddrivers=t15aa-system "${meson_options[@]}"
    meson compile -C "$stage/brisk" fprint-2 test-fte4800-enroll-seed
    meson test -C "$stage/brisk" --suite fte4800 --print-errorlogs
    meson setup "$stage/vendor" "$src" -Ddrivers=t15aa-vendor-system "${meson_options[@]}"
    meson compile -C "$stage/vendor" fprint-2
    compile_worker "$bridge" "$out/vendor-worker"

    for matcher_name in brisk vendor; do
        install -Dm0644 "$stage/$matcher_name/libfprint/libfprint-2.so.2.0.0" "$out/$matcher_name/libfprint-2.so.2.0.0"
        strip --strip-unneeded "$out/$matcher_name/libfprint-2.so.2.0.0"
    done
    strip --strip-unneeded "$out/vendor-worker"
    install -m0755 "$here/install.sh" "$release/"
    install -m0644 "$here/README.md" "$release/"
    install -m0755 "$here/packaging/"{bind-spidev,fte4800-fprintd-control} "$out/"
    install -m0644 "$here/packaging/"{80-fte4800-t15aa.conf,80-fte4800-t15aa-vendor.conf} "$out/"
    for unit in "${units[@]}"; do install -m0644 "$here/packaging/$unit" "$out/"; done
    install -m0644 "$src/COPYING" "$out/LIBFPRINT-COPYING"
    install -m0644 "$matcher/COPYING" "$out/BRISK-COPYING"
    install -m0644 "$bridge/LICENSES/LGPL-2.1-or-later.txt" "$out/VENDOR-BRIDGE-COPYING"

    archive_tmp=$(mktemp "$here/dist/.$bundle.XXXXXXXX.tar.xz")
    tar --sort=name --owner=0 --group=0 --numeric-owner -C "$stage" -cJf "$archive_tmp" "$bundle"
    chmod 0644 "$archive_tmp"
    mv -fT -- "$archive_tmp" "$archive"
    archive_tmp=
    printf '\n%s\n' "$archive"
)

has_hash() { [[ $(sha256sum < "$1") == "$2  -" ]]; }
fetch_dll() (
    [[ $EUID != 0 && $# -le 1 ]] || fail 'Usage (without sudo): bash install.sh --fetch-dll [output.dll]'
    export PATH=$safe_path
    umask 077
    out=${1:-$work/vendor-trial/ftWbioEngineAdapter.dll}
    url=https://catalog.s.download.windowsupdate.com/d/msdownload/update/driver/drvs/2023/03/e09de0fb-1dd7-4921-8b47-d78ddee90e1d_fb450d406219a3326ab0703613361b35506a559c.cab
    cab_sha=fd589acfa49cca3a1fde87190e9f84ebfb62dee7ecd282007a1b4b6bbd0a3faf
    if [[ -f $out ]] && has_hash "$out" "$dll_sha"; then
        printf '%s\n' "$out"
        exit 0
    fi
    for tool in curl cabextract; do
        command -v "$tool" >/dev/null || fail "Missing dependency: $tool"
    done
    mkdir -p -- "$(dirname -- "$out")"
    stage=$(mktemp -d -- "$(dirname -- "$out")/.fte4800-download.XXXXXXXX")
    trap 'rm -rf -- "$stage"' EXIT
    curl --proto '=https' --tlsv1.2 --fail --silent --show-error --max-time 60 "$url" -o "$stage/driver.cab"
    has_hash "$stage/driver.cab" "$cab_sha" || fail 'CAB checksum mismatch.'
    cabextract -q -s -p -F ftWbioEngineAdapter.dll "$stage/driver.cab" > "$stage/engine.dll"
    has_hash "$stage/engine.dll" "$dll_sha" || fail 'DLL checksum mismatch.'
    mv -fT -- "$stage/engine.dll" "$out"
    printf '%s\n' "$out"
)

# Developer-only, temporary builds. Do not install diagnostic binaries.
build_libfprint_test() (
    require_builder
    driver=fte4800_t15aa
    dest=$work/libfprint-build
    brisk=no
    if [[ $# == 1 && $1 == --brisk ]]; then
        driver=fte4800_t15aa_brisk
        dest=$work/libfprint-brisk-build
        brisk=yes
    elif (( $# )); then
        fail 'Usage: bash install.sh --build-libfprint [--brisk]'
    fi
    mkdir -p -- "$dest"
    stage=$(mktemp -d "$work/libfprint-test.XXXXXXXX")
    trap 'rm -rf -- "$stage"' EXIT
    stage_libfprint "$stage/src" "$brisk"
    meson setup "$stage/build" "$stage/src" -Ddrivers="$driver" "${meson_options[@]}"
    meson compile -C "$stage/build" fte4800-quality-test
    install -Dm0755 "$stage/build/libfprint/libfprint-2.so.2.0.0" "$dest/libfprint/libfprint-2.so.2.0.0"
    ln -sfn libfprint-2.so.2.0.0 "$dest/libfprint/libfprint-2.so.2"
    install -m0755 "$stage/build/fte4800-quality-test" "$dest/"
    printf '\nReady: %s/fte4800-quality-test\n' "$dest"
)

build_brisk_trial() (
    require_builder
    mkdir -p -- "$work"
    fetch_brisk_source
    stage=$(mktemp -d "$work/brisk-build.XXXXXXXX")
    trap 'rm -rf -- "$stage"' EXIT
    git -C "$brisk_cache" archive "$brisk_rev" COPYING libfprint/drivers/fte3600 libfprint/matchers/brisk tests/test-brisk-core.c |
        tar -xf - -C "$stage"
    fte=$stage/libfprint/drivers/fte3600
    sam=$fte/sam7-brisk/libfprint
    sources=("$fte/auth.c" "$fte/auth_profiles.c" "$sam/drivers/fte3600-brisk.c" "$sam/matchers/brisk/brisk.c")
    read -ra glib_cflags <<< "$(pkg-config --cflags glib-2.0)"
    read -ra glib_libs <<< "$(pkg-config --libs glib-2.0)"
    common=(-std=gnu11 -O2 -Wall -Wextra -Werror -fno-fast-math -ffp-contract=off
            -fexcess-precision=standard -frounding-math "${glib_cflags[@]}")
    opts=(-DFTE3600_ENABLE_PERSONAL_AUTH=1 -I"$fte/include" -I"$sam/drivers")
    cc=${CC:-cc}
    "$cc" "${common[@]}" "$stage/tests/test-brisk-core.c" "$stage/libfprint/matchers/brisk/brisk.c" \
        -o "$stage/test-brisk-core" "${glib_libs[@]}" -lm
    "$stage/test-brisk-core"
    "$cc" "${common[@]}" "${opts[@]}" -Wno-missing-field-initializers "$fte/test_auth.c" "${sources[@]}" \
        -o "$stage/test-auth" "${glib_libs[@]}" -lm
    "$stage/test-auth"
    "$cc" "${common[@]}" "${opts[@]}" -DWITH_BRISK_TRIAL \
        "$here/identity-probe.c" "$here/brisk-trial.c" "${sources[@]}" \
        -o "$stage/fte4800-brisk-trial" "${glib_libs[@]}" -lm
    mv -f -- "$stage/fte4800-brisk-trial" "$work/fte4800-brisk-trial"
    printf '\nReady: %s/fte4800-brisk-trial\n' "$work"
)

# Called by the standalone capture process only after it drops privileges.
vendor_sandbox() {
    [[ $EUID != 0 ]] || fail 'Refusing to run the DLL worker as root.'
    [[ $# == 0 || ( $# == 1 && $1 == --check ) ]] || exit 2
    export PATH=$safe_path
    umask 077
    ulimit -c 0
    local data=$work/vendor-trial
    [[ -x $data/worker && -r $data/ftWbioEngineAdapter.dll ]] || fail 'Run bash install.sh --build-vendor-trial first.'
    has_hash "$data/ftWbioEngineAdapter.dll" "$dll_sha" || fail 'FocalTech DLL checksum mismatch.'
    exec /usr/bin/bwrap --unshare-all --unshare-user --disable-userns --cap-drop ALL \
        --clearenv --die-with-parent --new-session --chdir / \
        --ro-bind /lib64/ld-linux-x86-64.so.2 /lib64/ld-linux-x86-64.so.2 \
        --ro-bind /lib64/libc.so.6 /lib64/libc.so.6 \
        --ro-bind "$data/worker" /app/worker \
        --ro-bind "$data/ftWbioEngineAdapter.dll" /app/engine.dll \
        --remount-ro / -- /app/worker "$@"
}

build_vendor_trial() (
    require_builder
    umask 077
    out=$work/vendor-trial
    mkdir -p -- "$out"
    stage=$(mktemp -d "$work/vendor-build.XXXXXXXX")
    trap 'rm -rf -- "$stage"' EXIT
    stage_bridge "$stage/bridge"
    fetch_dll >/dev/null
    compile_worker "$stage/bridge" "$stage/worker"
    "${CC:-cc}" -std=gnu11 -O2 -Wall -Wextra -Werror -DWITH_VENDOR_TRIAL \
        "$here/identity-probe.c" "$here/vendor-trial.c" -o "$stage/capture"
    install -m0600 "$stage/bridge/LICENSES/LGPL-2.1-or-later.txt" "$out/BRIDGE-COPYING"
    install -m0700 "$stage/worker" "$stage/capture" "$out/"
    if ! timeout 12s bash "$here/install.sh" --vendor-sandbox --check > "$stage/self-test.log" 2>&1; then
        tail -15 "$stage/self-test.log" >&2
        exit 2
    fi
    printf '\nFocalTech engine initialized in the sandbox. No samples processed.\n'
    printf 'Ready: sudo bash install.sh --probe --vendor-test (with system integration disabled)\n'
)

# Bind only the expected SPI sensor, and restore its state when the test exits.
run_probe() (
    require_source
    export PATH=$safe_path
    shopt -s nullglob
    name=spi-FTE4800:00
    dev=/sys/bus/spi/devices/$name
    driver=/sys/bus/spi/drivers/spidev
    mode=${1-}
    probe=$here/identity-probe
    quality=$work/libfprint-build/fte4800-quality-test
    brisk_quality=$work/libfprint-brisk-build/fte4800-quality-test
    brisk_test=$work/fte4800-brisk-trial
    vendor_test=$work/vendor-trial/capture
    (( $# <= 1 )) || fail 'Specify only one probe mode.'
    case $mode in
        ''|--check|--capture|--pm-test|--session|--sleep-test|--libfprint-test|--libfprint-brisk|--brisk-test|--vendor-test|--vendor-sleep-test) ;;
        *) fail 'Probe modes: --check, --capture, --pm-test, --session, --sleep-test, --libfprint-test, --libfprint-brisk, --brisk-test, --vendor-test, --vendor-sleep-test' ;;
    esac
    [[ $mode == --check || $EUID == 0 ]] || fail 'Run the active probe with sudo, or use --probe --check.'
    if [[ $mode != --check ]]; then
        exec 9>/run/fte4800-identity-probe.lock
        flock -n 9 || fail 'Another identity probe is running.'
    fi
    [[ $(</sys/class/dmi/id/product_name) == 'MEGABOOK T15AA' ]] || fail 'This test is limited to the MEGABOOK T15AA.'
    [[ -r $dev/modalias && -r $dev/firmware_node/path && -r $dev/driver_override ]] || fail "Missing SPI device or ACPI information: $dev"
    [[ $(<"$dev/modalias") == 'acpi:FTE4800:' && $(<"$dev/firmware_node/path") == '\_SB_.PC00.SPI1.FPNT' ]] || fail 'Unexpected ACPI ID or path.'
    [[ ! -e $dev/driver ]] || fail "The sensor is already bound: $(readlink "$dev/driver")"
    override=$(<"$dev/driver_override")
    [[ -z $override || $override == '(null)' ]] || fail "Refusing to change existing driver_override: $override"
    target=$(readlink -f "$dev")
    case $mode in
        --check) printf 'Found %s at %s, no driver bound. No changes made.\n' "$name" "$target"; exit 0 ;;
        --libfprint-test) [[ -x $quality ]] || fail 'Build first: bash install.sh --build-libfprint' ;;
        --libfprint-brisk) [[ -x $brisk_quality ]] || fail 'Build first: bash install.sh --build-libfprint --brisk' ;;
        --brisk-test) [[ -x $brisk_test ]] || fail 'Build first: bash install.sh --build-brisk-trial' ;;
        --vendor-test|--vendor-sleep-test)
            [[ -x $vendor_test ]] || fail 'Build first: bash install.sh --build-vendor-trial'
            [[ ! -e $active ]] || fail 'Disable system integration first: sudo /usr/local/bin/fte4800-fprintd-control disable' ;;
        *) [[ -x $probe ]] || fail "Build the probe first: make -C '$here'" ;;
    esac
    if [[ -z $mode || $mode == --pm-test ]]; then
        modprobe spidev
    else
        bufsiz=/sys/module/spidev/parameters/bufsiz
        modprobe spidev bufsiz=8192
        [[ -r $bufsiz ]] || fail 'Cannot read spidev.bufsiz.'
        if (( $(<"$bufsiz") < 8192 )); then
            nodes=(/sys/class/spidev/spidev*)
            if (( ${#nodes[@]} == 0 )); then
                fail "Small spidev buffer and no bound devices. Run: sudo modprobe -r spidev && sudo bash install.sh --probe $mode"
            fi
            fail 'spidev has a small buffer and other bound devices. Do not unload it while they are in use.'
        fi
    fi
    [[ -w $driver/bind ]] || fail 'The stock spidev driver is unavailable.'
    pm_changed=0
    if [[ $mode == --pm-test ]]; then
        controller=$(readlink -f /sys/bus/platform/devices/pxa2xx-spi.3)
        [[ $controller == /sys/devices/pci0000:00/0000:00:1e.3/pxa2xx-spi.3 &&
           $target == "$controller"/spi_master/*/"$name" ]] || fail 'Unexpected SPI controller; refusing to change runtime PM.'
        power=$controller/power
        pm_control=$power/control
        [[ -w $pm_control ]] || fail 'No writable controller power policy.'
        pm_original=$(<"$pm_control")
        [[ $pm_original == auto || $pm_original == on ]] || fail 'Unexpected controller power policy.'
    fi
    probe_cleanup() {
        local rc=$?
        trap - EXIT
        if [[ $(<"$dev/driver_override") == spidev ]]; then
            if [[ -e $driver/$name ]] && ! printf '%s\n' "$name" > "$driver/unbind"; then
                printf 'Failed to unbind %s from spidev.\n' "$name" >&2
                rc=2
            fi
            if ! printf '\n' > "$dev/driver_override"; then
                printf 'Failed to clear %s driver_override.\n' "$name" >&2
                rc=2
            fi
        fi
        if ((pm_changed)); then
            if printf '%s\n' "$pm_original" > "$pm_control"; then
                printf 'Restored controller power/control=%s.\n' "$pm_original"
            else
                printf 'Failed to restore controller power/control=%s. Reboot to reset it.\n' "$pm_original" >&2
                rc=2
            fi
        fi
        exit "$rc"
    }
    pm_snapshot() {
        printf 'Controller: control=%s status=%s autosuspend_delay=%s ms total_suspended=%s ms\n' \
            "$(<"$power/control")" "$(<"$power/runtime_status")" \
            "$(<"$power/autosuspend_delay_ms")" "$(<"$power/runtime_suspended_time")"
    }
    pm_compare() {
        local a_rc=0 b_rc=0
        sleep 0.3
        printf '\n=== A: current runtime power policy ===\n'
        pm_snapshot
        "$probe" "$node" --pm-test || a_rc=$?
        pm_snapshot
        if [[ $pm_original != auto ]]; then
            echo 'Controller already set to on; no auto vs on comparison.'
            return "$a_rc"
        fi
        pm_changed=1
        printf 'on\n' > "$pm_control"
        sleep 0.3
        printf '\n=== B: controller held active for this test ===\n'
        pm_snapshot
        "$probe" "$node" --pm-test || b_rc=$?
        pm_snapshot
        ((a_rc == 0 && b_rc == 0)) || return 2
    }
    trap probe_cleanup EXIT
    trap 'exit 130' INT
    trap 'exit 143' TERM
    trap 'exit 129' HUP
    printf 'spidev\n' > "$dev/driver_override"
    if [[ ! -e $driver/$name ]]; then printf '%s\n' "$name" > "$driver/bind"; fi
    for ((i = 0; i < 20; ++i)); do
        for entry in /sys/class/spidev/spidev*; do
            [[ $(readlink -f "$entry/device") == "$target" ]] || continue
            node=/dev/${entry##*/}
            [[ -c $node && $(stat -Lc '%Hr:%Lr' -- "$node") == $(<"$entry/dev") ]] || continue
            case $mode in
                --pm-test) pm_compare ;;
                --libfprint-test) "$quality" ;;
                --libfprint-brisk) "$brisk_quality" ;;
                --brisk-test) "$brisk_test" "$node" --brisk-test ;;
                --vendor-test|--vendor-sleep-test) "$vendor_test" "$node" "$mode" "$here/install.sh" ;;
                *) "$probe" "$node" "$@" ;;
            esac
            exit
        done
        sleep 0.1
    done
    fail 'spidev bound, but no matching device node appeared.'
)

mode=install
case ${1-} in
    --build|--build-brisk-trial|--build-vendor-trial)
        [[ $# == 1 ]] || { usage >&2; exit 2; }
        case $1 in
            --build) build_bundle ;;
            --build-brisk-trial) build_brisk_trial ;;
            --build-vendor-trial) build_vendor_trial ;;
        esac
        exit ;;
    --build-libfprint) shift; build_libfprint_test "$@"; exit ;;
    --fetch-dll) shift; fetch_dll "$@"; exit ;;
    --vendor-sandbox) shift; vendor_sandbox "$@"; exit ;;
    --probe) shift; run_probe "$@"; exit ;;
    -h|--help) usage; exit 0 ;;
    --install|--check|--uninstall) mode=${1#--}; shift ;;
    -*) usage >&2; exit 2 ;;
esac
[[ $# -le 1 && ( $mode != uninstall || $# == 0 ) && ${1-} != -* ]] || { usage >&2; exit 2; }
export PATH=$safe_path
if [[ $# == 1 ]]; then
    archive=$1
elif [[ -d $here/payload ]]; then
    payload=$here/payload
fi
[[ $mode == check || $EUID == 0 ]] || fail 'Use sudo to install or uninstall; --check does not need root.'

reload() { if [[ -d /run/systemd/system ]]; then systemctl daemon-reload; fi; }
remove_link() {
    local name=$1 target=$2
    if [[ -L $name && $(readlink -- "$name") == "$target" ]]; then rm -- "$name"; fi
}
remove_links() {
    remove_link "$control" "$prefix/fte4800-fprintd-control"
    for unit in "${units[@]}"; do remove_link "$unitdir/$unit" "$prefix/$unit"; done
}
if [[ $mode != check ]]; then
    exec 9>/run/fte4800-standalone-install.lock
    flock -n 9 || fail 'Another FTE4800 installation is running.'
fi

if [[ $mode == uninstall ]]; then
    [[ ! -L $prefix && -f $prefix/$marker && -x $prefix/fte4800-fprintd-control ]] ||
        fail 'No installation managed by this script was found.'
    current=$(readlink -- "$active" 2>/dev/null || :)
    if [[ $current == "$prefix/80-fte4800-t15aa.conf" || $current == "$prefix/80-fte4800-t15aa-vendor.conf" ]]; then
        [[ -d /run/systemd/system ]] || fail 'Boot the installed system before removing active integration.'
        "$prefix/fte4800-fprintd-control" disable
    fi
    remove_links
    for file in "${files[@]}" "${units[@]}" "$marker" ftWbioEngineAdapter.dll \
                brisk/libfprint-2.so.2 vendor/libfprint-2.so.2; do
        rm -f -- "$prefix/$file"
    done
    rmdir -- "$prefix/brisk" "$prefix/vendor" "$prefix" 2>/dev/null || :
    reload
    echo 'Standalone driver removed. Fingerprint enrollments were not deleted.'
    exit 0
fi

[[ $(uname -m) == x86_64 ]] || fail 'Only x86-64 is supported.'
ID=
. /etc/os-release
[[ $ID == altlinux || $ID == arch ]] || fail 'This archive targets ALT Linux and Arch Linux.'
for tool in ldd systemctl modprobe fprintd-enroll fprintd-verify; do
    command -v "$tool" >/dev/null || fail "Missing dependency: $tool (see README.md)."
done
[[ -x /usr/lib/fprintd ]] || fail 'The system fprintd daemon is missing.'
if [[ -z $payload ]]; then
    [[ -f $archive ]] || fail "Archive not found: $archive. Extract a trusted release and run its install.sh."
    archive=$(realpath -- "$archive")
fi

work=$(mktemp -d)
created=0
install_stage=
cleanup() {
    local status=$?
    if (( status && created )); then
        remove_links || :
        rm -rf -- "$prefix"
        reload || :
    fi
    if [[ -n $install_stage ]]; then rm -rf -- "$install_stage"; fi
    rm -rf -- "$work"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
mkdir -- "$work/brisk" "$work/vendor"
# Snapshot known files only, with installer-owned permissions.
if [[ -z $payload ]]; then
    cp -- "$archive" "$work/release.tar.xz"
fi
for file in "${files[@]}" "${units[@]}"; do
    if [[ -n $payload ]]; then
        [[ -f $payload/$file && ! -L $payload/$file ]] || fail "Missing regular payload file: $file"
        install -m0644 -- "$payload/$file" "$work/$file"
    else
        tar -xJOf "$work/release.tar.xz" -- "$bundle/payload/$file" > "$work/$file"
    fi
    [[ -s $work/$file ]] || fail "Empty payload file: $file"
done
rm -f -- "$work/release.tar.xz"
chmod 0755 "$work/"{bind-spidev,vendor-worker,fte4800-fprintd-control}
for matcher in brisk vendor; do ln -s libfprint-2.so.2.0.0 "$work/$matcher/libfprint-2.so.2"; done

resolve() {
    local output
    if ! output=$(LD_LIBRARY_PATH="$1" ldd -r "$2" 2>&1) ||
       grep -Eq 'not found|undefined symbol' <<< "$output"; then
        printf '%s\n' "$output" >&2
        fail 'The archive is not binary-compatible with this system; check dependencies in README.md.'
    fi
    if [[ -n $1 && $output != *"libfprint-2.so.2 => $1/libfprint-2.so.2"* ]]; then
        fail 'The system daemon did not select the private library.'
    fi
}
for matcher in brisk vendor; do resolve "$work/$matcher" /usr/lib/fprintd; done
resolve '' "$work/vendor-worker"
printf 'Binary compatibility checks passed on %s.\n' "$ID"
if [[ $mode == check ]]; then exit 0; fi

[[ ! -e $prefix && ! -L $prefix && ! -e $active && ! -L $active ]] || fail \
    "Existing FTE4800 files or configuration found. Disable and remove the previous installation first; set aside any leftover DLL under $prefix."
[[ ! -e $control && ! -L $control ]] || fail "Will not overwrite $control."
for unit in "${units[@]}"; do
    for directory in /etc/systemd/system /usr/lib/systemd/system "$unitdir"; do
        [[ ! -e $directory/$unit && ! -L $directory/$unit ]] || fail "Will not overwrite $directory/$unit."
    done
done
install -d -m0755 -- "$unitdir" "$(dirname -- "$control")"
install_stage=$(mktemp -d /usr/lib/.fte4800-install.XXXXXXXX)
cp -a -- "$work/." "$install_stage/"
chmod 0755 "$install_stage"
: > "$install_stage/$marker"
mv -nT -- "$install_stage" "$prefix"
[[ ! -e $install_stage ]] || fail 'Install path was created by another process.'
created=1
for unit in "${units[@]}"; do ln -s -- "$prefix/$unit" "$unitdir/$unit"; done
ln -s -- "$prefix/fte4800-fprintd-control" "$control"
reload
echo 'Installed both matchers. Fingerprint authentication was not enabled.'
printf 'To enable BRISK: sudo %s enable\n' "$control"
