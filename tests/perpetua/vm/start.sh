#!/usr/bin/env bash
# One start of a kernel in the virtual tablet, as U-Boot or as kexec does it.
#
# Usage: start.sh OUT uboot IMAGE TREE RAMDISK WORDS    TREE = what U-Boot passes
#        start.sh OUT kexec IMAGE TREE RAMDISK WORDS    TREE = what kexec -l passes
#        start.sh OUT destroyed ...                     as uboot, after a failed overlay
#
# WORDS go in front of U-Boot's arguments, where the maker of a boot image puts
# them. For kexec they are the whole command line.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=$1 how=$2 image=$3 tree=$4 ramdisk=$5 words=$6
mkdir -p "$out"
dtc -q -I dtb -O dtb -p 65536 -o "$out/tree.dtb" "$tree"
state=$how
if [ "$how" != kexec ]; then
  state=uboot initrd=0x85500000 options=
  args="$words $(fdtget -t s "$out/tree.dtb" /chosen bootargs)"
else
  # kexec-tools puts the kernel at the start of the memory and the rest behind it.
  image_size=$(od -An -t u8 -j 16 -N 8 "$image" | tr -d ' ')
  initrd=$((0x80000000 + image_size))
  tree_at=$(((initrd + $(stat -L -c %s "$ramdisk") + 0x1fffff) / 0x200000 * 0x200000))
  options=kernel-addr=0x80000000,dt-addr=$tree_at,initrd-addr=$initrd
  args=$words
fi
end=$((initrd + $(stat -L -c %s "$ramdisk")))
fdtput -t s "$out/tree.dtb" /chosen bootargs "$args"
fdtput -t x "$out/tree.dtb" /chosen linux,initrd-start 0 "$(printf %x $((initrd)))"
fdtput -t x "$out/tree.dtb" /chosen linux,initrd-end 0 "$(printf %x $end)"
if [ "$how" = destroyed ]; then
  # What libfdt leaves of a tree that an overlay did not fit.
  printf '\377\377\377\377' | dd of="$out/tree.dtb" conv=notrunc status=none
fi
bash "$here/run.sh" "$out" "$state" "$image" "$out/tree.dtb" "$ramdisk" "$options"
