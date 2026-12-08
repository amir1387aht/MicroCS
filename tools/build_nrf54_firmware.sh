#!/bin/sh
# Release firmware for the nRF54LM20A boards: MicroCS with C# threads, Bluetooth LE with persistent
# bonds and power modes (plus the PDM microphone on the XIAO).
# Run from the root of a ports/zephyr/west-nrf54.yml workspace (Zephyr 4.5.0) with the SDK and
#   pip install -r zephyr/scripts/requirements-base.txt -r bootloader/mcuboot/scripts/requirements.txt
#
#   sh microcs/tools/build_nrf54_firmware.sh [--target <target>] [build dir] [output dir] [version]
#
# Targets and what they write to <out>:
#   nrf54lm20dk (default)  nRF54LM20 DK: MCUboot with serial recovery on the J-Link UART + MicroCS
#       microcs-<v>-nrf54lm20dk.hex           MCUboot + MicroCS: first install (nRF Connect
#                                             Programmer, nrfutil, J-Link) - files are kept
#       microcs-<v>-nrf54lm20dk.bin           the signed image serial recovery installs: Web
#                                             Flasher, mcumgr (updates)
#   xiao_nrf54lm20a        Seeed Studio XIAO nRF54LM20A (V1, on-board SAMD11 CMSIS-DAP debugger):
#                          MicroCS alone from 0x0, no bootloader - the debugger programs it
#       microcs-<v>-xiao_nrf54lm20a.bin       raw image from 0x0: Web Flasher (WebUSB, SWD)
#       microcs-<v>-xiao_nrf54lm20a.hex       the same for pyOCD / OpenOCD / nrfutil / west flash
#   xiao_nrf54lm20a_v2     XIAO nRF54LM20A V2 (native USB, no debugger): MCUboot with serial
#                          recovery on USB + MicroCS with its console on USB
#       microcs-<v>-xiao_nrf54lm20a_v2.bin    signed image: Web Flasher / mcumgr over USB (updates)
#       microcs-<v>-xiao_nrf54lm20a_v2-full.bin  raw MCUboot + MicroCS from 0x0: the first
#                                             install over SWD with any CMSIS-DAP probe (Web
#                                             Flasher) - replaces Seeed's factory bootloader
#       microcs-<v>-xiao_nrf54lm20a_v2.hex    the same as Intel HEX (pyOCD, OpenOCD, J-Link)
set -eu
mcs=$(cd "$(dirname "$0")/.." && pwd)
ex=$mcs/ports/zephyr/example
target=nrf54lm20dk
if [ "${1:-}" = "--target" ]; then
    target=${2:?--target needs a name}
    shift 2
fi
case $target in
    nrf54lm20dk) board=nrf54lm20dk/nrf54lm20a/cpuapp ;;
    xiao_nrf54lm20a|xiao_nrf54lm20a_v2) board=xiao_nrf54lm20a/nrf54lm20a/cpuapp ;;
    *) echo "build_nrf54_firmware: unknown target '$target' (nrf54lm20dk, xiao_nrf54lm20a, xiao_nrf54lm20a_v2)" >&2; exit 1 ;;
esac
build=${1:-build/$target-release}
out=${2:-out}
version=${3:-$(sed -n 's/^#define MCS_VERSION_STRING "\(.*\)"/\1/p' "$mcs/include/mcs.h")}
# MCUboot image versions are major.minor.revision+build
imgver=$(printf '%s' "$version" | sed -n 's/^\([0-9]\{1,3\}\.[0-9]\{1,3\}\.[0-9]\{1,5\}\).*/\1/p')
[ -n "$imgver" ] || { echo "build_nrf54_firmware: version '$version' is not major.minor.patch" >&2; exit 1; }
mkdir -p "$build" "$out"
build=$(cd "$build" && pwd)
out=$(cd "$out" && pwd)
verconf=$(cd "$build/.." && pwd)/$target-version.conf    # outside the pristine build dir
printf 'CONFIG_MCUBOOT_IMGTOOL_SIGN_VERSION="%s+0"\n' "$imgver" > "$verconf"
features="$ex/overlay-threads.conf;$ex/overlay-ble.conf;$ex/overlay-poweroff.conf"
name=microcs-$version-$target

# fail rather than publish an image without the features the release promises
need() { grep -qx "$1" "$2" || { echo "build_nrf54_firmware: $2 lacks $1" >&2; exit 1; }; }
symbols() {
    nm=$(sed -n 's/^CMAKE_NM:FILEPATH=//p' "$1/CMakeCache.txt")
    "$nm" "$1/zephyr/zephyr.elf" > "$build/symbols.txt"
    shift
    for s in mcs_capability_names mcs_zephyr_ble mcs_zephyr_hal_init "$@"; do
        # static functions may carry a compiler suffix (z_mic_open.constprop.0)
        grep -Eq " $s(\.[A-Za-z0-9_.]+)?\$" "$build/symbols.txt" || { echo "build_nrf54_firmware: $s not linked" >&2; exit 1; }
    done
}
common_app_checks() {
    for c in CONFIG_MICROCS_BLE=y CONFIG_BT_SETTINGS=y CONFIG_SETTINGS_ZMS=y CONFIG_BT_APP_PASSKEY=y \
             CONFIG_MICROCS_THREADS=y CONFIG_POWEROFF=y; do
        need "$c" "$1/zephyr/.config"
    done
}

if [ "$target" = xiao_nrf54lm20a ]; then
    # no bootloader: the on-board debugger (and the Web Flasher through it) writes RRAM directly
    west build -p always -b "$board" -d "$build" "$ex" -- \
        -DEXTRA_CONF_FILE="$features;$ex/release-xiao_nrf54lm20a.conf"
    app=$build
    common_app_checks "$app"
    need CONFIG_AUDIO_DMIC=y "$app/zephyr/.config"
    # linked into mcs_code_partition, 1 MB from 0x0 (Zephyr 4.5 mapped partitions have no
    # CONFIG_FLASH_LOAD_OFFSET / SIZE: read from the devicetree)
    python3 "$mcs/tools/check_code_partition.py" "$app/zephyr" 0x0 0x100000
    if grep -q '^CONFIG_BOOTLOADER_MCUBOOT=y' "$app/zephyr/.config"; then
        echo "build_nrf54_firmware: the XIAO V1 image must not expect MCUboot" >&2; exit 1
    fi
    symbols "$app" z_mic_open
    python3 "$mcs/tools/check_nrf54_image.py" --raw "$app/zephyr/zephyr.bin" "$app/zephyr/zephyr.hex"
    cp "$app/zephyr/zephyr.bin" "$out/$name.bin"
    cp "$app/zephyr/zephyr.hex" "$out/$name.hex"
    ls -l "$out/$name".*
    exit 0
fi

if [ "$target" = nrf54lm20dk ]; then
    west build -p always --sysbuild -b "$board" -d "$build" "$ex" -- \
        -DSB_CONF_FILE="$ex/sysbuild-nrf54lm20dk.conf" \
        -DEXTRA_CONF_FILE="$features;$ex/release-nrf54lm20dk.conf;$verconf" \
        -DEXTRA_DTC_OVERLAY_FILE="$ex/nrf54lm20dk-mcuboot.overlay" \
        -Dmcuboot_EXTRA_CONF_FILE="$ex/mcuboot/nrf54lm20dk.conf" \
        -Dmcuboot_EXTRA_DTC_OVERLAY_FILE="$ex/mcuboot/nrf54lm20dk.overlay"
    layout=nrf54lm20dk
    load=0x10000 size=0xf0000
    bootcfg="CONFIG_BOOT_SERIAL_UART=y CONFIG_BOOT_SERIAL_WAIT_FOR_DFU=y"
else
    west build -p always --sysbuild -b "$board" -d "$build" "$ex" -- \
        -DSB_CONF_FILE="$ex/sysbuild-xiao_nrf54lm20a-v2.conf" \
        -DEXTRA_CONF_FILE="$features;$ex/release-xiao_nrf54lm20a.conf;$ex/overlay-usbd.conf;$ex/xiao_nrf54lm20a-v2.conf;$verconf" \
        -DEXTRA_DTC_OVERLAY_FILE="$ex/xiao_nrf54lm20a-v2-hw.overlay;$ex/xiao_nrf54lm20a-v2.overlay" \
        -Dmcuboot_EXTRA_CONF_FILE="$ex/mcuboot/xiao_nrf54lm20a-v2.conf" \
        -Dmcuboot_EXTRA_DTC_OVERLAY_FILE="$ex/xiao_nrf54lm20a-v2-hw.overlay;$ex/mcuboot/xiao_nrf54lm20a-v2.overlay"
    layout=xiao_nrf54lm20a_v2
    load=0x18000 size=0xe8000
    bootcfg="CONFIG_BOOT_SERIAL_CDC_ACM=y CONFIG_BOOT_SERIAL_BOOT_MODE=y CONFIG_USB_DEVICE_STACK_NEXT=y"
fi

# sysbuild builds each image in a folder named after it: mcuboot, and the application's
# folder name (example) - found through its signed image
boot=$build/mcuboot
signed=$(ls "$build"/*/zephyr/zephyr.signed.bin 2>/dev/null | grep -v "^$boot/" | head -n 1)
[ -n "$signed" ] || { echo "build_nrf54_firmware: no signed MicroCS image in $build" >&2; exit 1; }
app=$(dirname "$(dirname "$signed")")
for f in "$app/zephyr/zephyr.signed.bin" "$app/zephyr/zephyr.signed.hex" "$boot/zephyr/zephyr.hex"; do
    [ -f "$f" ] || { echo "build_nrf54_firmware: missing $f" >&2; exit 1; }
done
common_app_checks "$app"
for c in CONFIG_BOOTLOADER_MCUBOOT=y CONFIG_MCUBOOT_BOOTLOADER_MODE_SINGLE_APP=y CONFIG_ROM_START_OFFSET=0x800; do
    need "$c" "$app/zephyr/.config"
done
# linked into slot 0 (load / size above; from the devicetree with Zephyr 4.5 mapped partitions)
python3 "$mcs/tools/check_code_partition.py" "$app/zephyr" "$load" "$size"
for c in CONFIG_SINGLE_APPLICATION_SLOT=y CONFIG_MCUBOOT_SERIAL=y CONFIG_BOOT_MGMT_ECHO=y \
         CONFIG_BOOT_SERIAL_IMG_GRP_SLOT_INFO=y CONFIG_BOOT_SIGNATURE_TYPE_ED25519=y $bootcfg; do
    need "$c" "$boot/zephyr/.config"
done
if [ "$target" = xiao_nrf54lm20a_v2 ]; then
    for c in CONFIG_USB_DEVICE_STACK_NEXT=y CONFIG_RETENTION_BOOT_MODE=y CONFIG_AUDIO_DMIC=y; do
        need "$c" "$app/zephyr/.config"
    done
    symbols "$app" z_bootloader z_mic_open
else
    symbols "$app"
fi

zephyr=$(west topdir)/zephyr
python3 "$zephyr/scripts/build/mergehex.py" -o "$build/merged.hex" "$boot/zephyr/zephyr.hex" "$app/zephyr/zephyr.signed.hex"
python3 "$mcs/tools/check_nrf54_image.py" --layout "$layout" "$app/zephyr/zephyr.signed.bin" "$build/merged.hex" "$imgver"
cp "$build/merged.hex" "$out/$name.hex"
cp "$app/zephyr/zephyr.signed.bin" "$out/$name.bin"
if [ "$target" = xiao_nrf54lm20a_v2 ]; then
    # one raw image from 0x0 (gaps 0xFF) for programmers that take a .bin: the Web Flasher's SWD
    python3 "$mcs/tools/check_nrf54_image.py" --full "$build/merged.hex" "$out/$name-full.bin"
fi
ls -l "$out/$name".* "$out/$name"-*.bin 2>/dev/null || true
