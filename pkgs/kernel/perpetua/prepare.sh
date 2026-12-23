#!/usr/bin/env bash
# Put the JingPad A1 into a linux-perpetua tree.
#
# Usage: prepare.sh KERNEL_TREE
#
# The patches add what Perpetua lacks for this tablet, one subject each. The
# device trees, the configuration fragments and the device entry are files here,
# because they change more often than a patch is good for.
set -euo pipefail
tree=$1 here=$(cd "$(dirname "$0")" && pwd)

for patch in "$here"/patches/*.patch; do
  echo "${patch##*/}"
  # Without fuzz, a hunk that moved to a wrong place fails here.
  patch -d "$tree" -p1 --batch --forward --fuzz=0 --no-backup-if-mismatch --silent < "$patch"
done

dts=$tree/arch/arm64/boot/dts/sprd
install -m 0644 "$here"/dts/* "$dts/"
sed -i 's/^\(\t*\)ums512-1h10\.dtb.*/\1ud710-jingling-jingpad-a1.dtb \\\n&/' "$dts/Makefile"
grep -q 'ud710-jingling-jingpad-a1\.dtb' "$dts/Makefile"
install -m 0644 "$here/ud710.config" "$tree/arch/arm64/configs/"
mkdir -p "$tree/devices/jingpad-a1"
install -m 0644 "$here/device" "$tree/devices/jingpad-a1/"
# What NixOS asks for is one list for both kernels.
cat "$here/kernel.config" "$here/../config/nixos.config" > "$tree/devices/jingpad-a1/kernel.config"
