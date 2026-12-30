#!/bin/sh
# Install the EwokOS GB10 boot bundle onto a FAT32 EFI System Partition.
#
#   sudo ./tools/install-esp.sh [esp-mount-point]     (default /boot/efi)
#
# Layout written (only this subdirectory; boot entries and data partitions
# outside <esp>/EFI/ewokos are left untouched):
#   <esp>/EFI/ewokos/BOOTAA64.EFI
#   <esp>/EFI/ewokos/KERNEL.BIN
#   <esp>/EFI/ewokos/ROOTFS.IMG     (minimal ramfs: rescue console +
#                                    netprobe + boot-logd + boot-watchdog)
#
# Persistent logs (created once, never overwritten by an update):
#   <esp>/EFI/ewokos/LOADER.LOG     UEFI loader console (overwritten per boot)
#   <esp>/EFI/ewokos/SPARK.LOG      preallocated 1MB boot-log ring
#                                   snapshots (rotating per-boot slots)
#
# Add a firmware boot entry for \EFI\ewokos\BOOTAA64.EFI or start it from
# the UEFI shell.  The boot watchdog resets the board through firmware/PSCI
# if any boot stage fails, and after the 3600 s default profile lifetime.
set -eu
cd "$(dirname "$0")/.."

ESP=${1:-/boot/efi}
DIST=${DIST:-$PWD/efi/dist}

[ -d "$DIST/EFI/ewokos" ] || {
    echo "ERROR: missing $DIST/EFI/ewokos (run: make -C efi dist)" >&2
    exit 1
}
[ -d "$ESP/EFI" ] || {
    echo "ERROR: $ESP does not look like a mounted ESP (no EFI directory)" >&2
    exit 1
}
for f in BOOTAA64.EFI KERNEL.BIN ROOTFS.IMG; do
    [ -f "$DIST/EFI/ewokos/$f" ] || {
        echo "ERROR: missing $DIST/EFI/ewokos/$f" >&2
        exit 1
    }
done

mkdir -p "$ESP/EFI/ewokos"
for f in BOOTAA64.EFI KERNEL.BIN ROOTFS.IMG; do
    cp "$DIST/EFI/ewokos/$f" "$ESP/EFI/ewokos/$f.new"
    mv -f "$ESP/EFI/ewokos/$f.new" "$ESP/EFI/ewokos/$f"
done
# SPARK.LOG is owned by the booted kernel (raw NVMe writes into the FAT32
# cluster chain published by the loader).  Preallocate it here on first
# install; never truncate an existing file so earlier boot snapshots remain.
LOG="$ESP/EFI/ewokos/SPARK.LOG"
if [ ! -f "$LOG" ]; then
    dd if=/dev/zero of="$LOG" bs=1024 count=1024 2>/dev/null
fi
if [ ! -f "$ESP/EFI/ewokos/LOADER.LOG" ]; then
    : > "$ESP/EFI/ewokos/LOADER.LOG"
fi
sync

echo "installed EwokOS boot bundle to $ESP/EFI/ewokos"
echo "  BOOTAA64.EFI KERNEL.BIN ROOTFS.IMG (SPARK.LOG preallocated if absent)"
echo ""
echo "Persistent logs after a boot (read from a recovery environment with the ESP mounted):"
echo "  $ESP/EFI/ewokos/LOADER.LOG   (UEFI loader console)"
echo "  $ESP/EFI/ewokos/SPARK.LOG    (kernel/user log slots)"
echo "  python3 hardwares/nvidia/dgx.spark/tools/read-log.py $ESP/EFI/ewokos/SPARK.LOG"
echo ""
echo "Boot the bundle:"
echo "  - UEFI Shell: fs0:\\EFI\\ewokos\\BOOTAA64.EFI"
echo "  - or add a firmware boot entry for \\EFI\\ewokos\\BOOTAA64.EFI:"
echo "    efibootmgr -c -d <disk> -p 1 -L 'EwokOS Debug' \\"
echo "               -l '\\EFI\\ewokos\\BOOTAA64.EFI'"
echo ""
echo "The boot watchdog resets through firmware/PSCI on boot failure or after"
echo "the 3600 s profile lifetime.  Keep recovery boot media available; remove"
echo "the bundle with: rm -rf $ESP/EFI/ewokos"
