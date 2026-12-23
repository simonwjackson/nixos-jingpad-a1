#!/usr/bin/env bash
# Perpetua's devices/check, on a finished kernel.
#
# Usage: check-device.sh KERNEL_SOURCE KERNEL DTB [BASE_COMMIT]
#
# devices/check wants an object directory; this makes one of the finished files. With
# BASE_COMMIT the source has to be a git tree, and the added code is searched for what
# Perpetua refuses.
set -euo pipefail
source=$1 kernel=$2 dtb=$3 base=${4:-}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/arch/arm64/boot/dts/$(dirname "$dtb")"
cp "$kernel/config" "$work/.config"
cp "$kernel/Image" "$work/arch/arm64/boot/"
cp "$kernel/dtbs/$dtb" "$work/arch/arm64/boot/dts/$dtb"
# The tree of the other Unisoc device, to compare the descriptions.
other=sprd/ums9230-doogee-p3mini
if command -v cpp > /dev/null; then
  cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp -I "$source/scripts/dtc/include-prefixes" -I "$source/include" \
    "$source/arch/arm64/boot/dts/$other.dts" | dtc -q -I dts -O dtb -o "$work/arch/arm64/boot/dts/$other.dtb" -
fi
cd "$source"
python3 devices/check jingpad-a1 "$work" $base
