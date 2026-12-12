#!/bin/bash
# Temporary spidev binding for the FTE4800 reader on the TECNO MEGABOOK T15AA.
set -euo pipefail
export PATH=/usr/sbin:/usr/bin:/sbin:/bin
shopt -s nullglob

name=spi-FTE4800:00
dev=/sys/bus/spi/devices/$name
driver=/sys/bus/spi/drivers/spidev
dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
probe=$dir/identity-probe
quality_test=$dir/.work/libfprint-build/fte4800-quality-test
brisk_quality_test=$dir/.work/libfprint-brisk-build/fte4800-quality-test
brisk_test=$dir/.work/fte4800-brisk-trial
vendor_test=$dir/.work/vendor-trial/capture

fail() {
    printf '%s\n' "$*" >&2
    exit 2
}

check() {
    [[ $(</sys/class/dmi/id/product_name) == 'MEGABOOK T15AA' ]] ||
        fail "This test is limited to the MEGABOOK T15AA."
    [[ -r $dev/modalias && -r $dev/firmware_node/path && -r $dev/driver_override ]] ||
        fail "Missing SPI device or ACPI information: $dev"
    [[ $(<"$dev/modalias") == 'acpi:FTE4800:' &&
       $(<"$dev/firmware_node/path") == '\_SB_.PC00.SPI1.FPNT' ]] ||
        fail 'Unexpected ACPI ID or path.'
    [[ ! -e $dev/driver ]] ||
        fail "The sensor is already bound: $(readlink "$dev/driver")"
    override=$(<"$dev/driver_override")
    [[ -z $override || $override == '(null)' ]] ||
        fail "Refusing to change existing driver_override: $override"
}

if [[ ${1-} == --check && $# == 1 ]]; then
    check
    printf 'Found %s at %s, no driver bound. No changes made.\n' \
        "$name" "$(readlink -f "$dev")"
    exit 0
fi
mode=${1-}
args=()
if [[ $# == 1 && ( $mode == --capture || $mode == --pm-test ||
                    $mode == --session || $mode == --sleep-test ||
                    $mode == --libfprint-test || $mode == --brisk-test ||
                    $mode == --libfprint-brisk || $mode == --vendor-test || $mode == --vendor-sleep-test ) ]]; then
    args=("$mode")
else
    [[ $# == 0 ]] || fail 'Usage: bash probe.sh [--check | --capture | --pm-test | --session | --sleep-test | --libfprint-test | --brisk-test | --libfprint-brisk | --vendor-test | --vendor-sleep-test]'
fi
[[ $EUID == 0 ]] || fail 'Run the active probe with sudo, or use --check.'
if [[ $mode == --libfprint-test ]]; then
    [[ -x $quality_test ]] || fail "Build the private libfprint first: bash '$dir/build-libfprint.sh'"
elif [[ $mode == --libfprint-brisk ]]; then
    [[ -x $brisk_quality_test ]] || fail "Build the private libfprint BRISK driver first: bash '$dir/build-libfprint.sh' --brisk"
elif [[ $mode == --brisk-test ]]; then
    [[ -x $brisk_test ]] || fail "Build the BRISK trial first: bash '$dir/build-brisk-trial.sh'"
elif [[ $mode == --vendor-test || $mode == --vendor-sleep-test ]]; then
    [[ -x $vendor_test ]] || fail "Build the DLL trial first: bash '$dir/build-vendor-trial.sh'"
    [[ ! -e /etc/systemd/system/fprintd.service.d/80-fte4800-t15aa.conf ]] ||
        fail 'Disable system integration first: sudo fte4800-fprintd-control disable'
else
    [[ -x $probe ]] || fail "Build the probe first: make -C '$dir'"
fi
exec 9>/run/fte4800-identity-probe.lock
flock -n 9 || fail 'Another identity probe is running.'
check

pm_control=
pm_original=
pm_changed=0

cleanup() {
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
    local power=$1
    printf 'Controller: control=%s status=%s autosuspend_delay=%s ms total_suspended=%s ms\n' \
        "$(<"$power/control")" "$(<"$power/runtime_status")" \
        "$(<"$power/autosuspend_delay_ms")" "$(<"$power/runtime_suspended_time")"
}

pm_compare() {
    local node=$1 power=$2 a_rc=0 b_rc=0
    sleep 0.3
    printf '\n=== A: current runtime power policy ===\n'
    pm_snapshot "$power"
    "$probe" "$node" --pm-test || a_rc=$?
    pm_snapshot "$power"
    if [[ $pm_original != auto ]]; then
        printf 'Controller already set to on; no auto vs on comparison.\n'
        return "$a_rc"
    fi

    pm_changed=1
    printf 'on\n' > "$pm_control"
    sleep 0.3
    printf '\n=== B: controller held active for this test ===\n'
    pm_snapshot "$power"
    "$probe" "$node" --pm-test || b_rc=$?
    pm_snapshot "$power"
    ((a_rc == 0 && b_rc == 0)) || return 2
}

if [[ $mode == --capture || $mode == --session || $mode == --sleep-test ||
      $mode == --libfprint-test || $mode == --brisk-test || $mode == --libfprint-brisk ||
      $mode == --vendor-test || $mode == --vendor-sleep-test ]]; then
    bufsiz=/sys/module/spidev/parameters/bufsiz
    modprobe spidev bufsiz=8192
    [[ -r $bufsiz ]] || fail 'Cannot read spidev.bufsiz.'
    if (($(<"$bufsiz") < 8192)); then
        nodes=(/sys/class/spidev/spidev*)
        if ((${#nodes[@]} == 0)); then
            fail "spidev is already loaded with a small buffer and no bound devices. Run: sudo modprobe -r spidev && sudo bash probe.sh $mode"
        fi
        fail 'spidev has a small buffer and other bound devices. Do not unload it while they are in use.'
    fi
else
    modprobe spidev
fi
[[ -w $driver/bind ]] || fail 'The stock spidev driver is unavailable.'
target=$(readlink -f "$dev")
if [[ $mode == --pm-test ]]; then
    controller=$(readlink -f /sys/bus/platform/devices/pxa2xx-spi.3)
    [[ $controller == /sys/devices/pci0000:00/0000:00:1e.3/pxa2xx-spi.3 &&
       $target == "$controller"/spi_master/*/"$name" ]] ||
        fail 'Unexpected SPI controller; refusing to change runtime PM.'
    pm_control=$controller/power/control
    [[ -w $pm_control ]] || fail 'No writable controller power policy.'
    pm_original=$(<"$pm_control")
    [[ $pm_original == auto || $pm_original == on ]] || fail 'Unexpected controller power policy.'
fi
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP
printf 'spidev\n' > "$dev/driver_override"
if [[ ! -e $driver/$name ]]; then
    printf '%s\n' "$name" > "$driver/bind"
fi

# Ignore other spidev devices, including any attached to the flash controller.
for ((i = 0; i < 20; ++i)); do
    for entry in /sys/class/spidev/spidev*; do
        [[ $(readlink -f "$entry/device") == "$target" ]] || continue
        node=/dev/${entry##*/}
        if [[ -c $node && $(stat -Lc '%Hr:%Lr' -- "$node") == $(<"$entry/dev") ]]; then
            if [[ $mode == --pm-test ]]; then
                pm_compare "$node" "$controller/power"
            elif [[ $mode == --libfprint-test ]]; then
                "$quality_test"
            elif [[ $mode == --libfprint-brisk ]]; then
                "$brisk_quality_test"
            elif [[ $mode == --brisk-test ]]; then
                "$brisk_test" "$node" --brisk-test
            elif [[ $mode == --vendor-test || $mode == --vendor-sleep-test ]]; then
                "$vendor_test" "$node" "$mode" "$dir/vendor-sandbox.sh"
            else
                "$probe" "$node" "${args[@]}"
            fi
            exit
        fi
    done
    sleep 0.1
done
fail 'spidev bound, but no matching device node appeared.'
