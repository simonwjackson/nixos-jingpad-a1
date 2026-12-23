#!/usr/bin/env bash
# One start of a kernel in the virtual tablet, as U-Boot or as kexec does it.
#
# Usage: start.sh OUT uboot IMAGE TREE RAMDISK WORDS    TREE = what U-Boot passes
#        start.sh OUT kexec IMAGE TREE RAMDISK WORDS    TREE = what kexec -l passes
#
# WORDS go in front of U-Boot's arguments, where the maker of a boot image puts
# them. For kexec they are the whole command line.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=$1 how=$2 image=$3 tree=$4 ramdisk=$5 words=$6
mkdir -p "$out"
dtc -q -I dtb -O dtb -p 65536 -o "$out/tree.dtb" "$tree"
if [ "$how" = uboot ]; then
  initrd=0x85500000 options=
  args="$words $(fdtget -t s "$out/tree.dtb" /chosen bootargs)"
else
  # kexec-tools takes free memory; these places are free in both memory maps.
  initrd=0xa8000000 options=kernel-addr=0xa0000000,dt-addr=0xa7e00000,initrd-addr=$initrd
  args=$words
fi
end=$((initrd + $(stat -L -c %s "$ramdisk")))
fdtput -t s "$out/tree.dtb" /chosen bootargs "$args"
if [ -z "${NO_RAMDISK:-}" ]; then
  fdtput -t x "$out/tree.dtb" /chosen linux,initrd-start 0 "$(printf %x $((initrd)))"
  fdtput -t x "$out/tree.dtb" /chosen linux,initrd-end 0 "$(printf %x $end)"
else
  fdtput -d "$out/tree.dtb" /chosen linux,initrd-start 2>/dev/null || true
fi
bash "$here/run.sh" "$out" "$how" "$image" "$out/tree.dtb" "$ramdisk" "$options"
