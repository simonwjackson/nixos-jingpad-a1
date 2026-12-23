#!/usr/bin/env bash
# Perpetua's devices/check, on a finished kernel.
#
# Usage: check-device.sh KERNEL_SOURCE KERNEL DTB [BASE_COMMIT]
#
# devices/check wants an object directory; this makes one of the finished files. With
# BASE_COMMIT the source has to be a git tree, and the added code is searched for what
# Perpetua refuses.
#
# RECORD=FILE writes the findings of dt-schema to FILE instead of comparing them.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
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
if [ -n "$base" ]; then
  cd "$source"
  exec python3 devices/check jingpad-a1 "$work" "$base"
fi
# Links to the source and copies of what the check searches, so that the list of accepted
# findings can change without a new kernel.
mkdir "$work/tree"
ln -s "$source"/* "$work/tree/"
rm "$work/tree"/{devices,Documentation}
cp -r "$source"/{devices,Documentation} "$work/tree/"
chmod -R u+w "$work/tree"/{devices,Documentation}
known=devices/jingpad-a1/dt-schema.known
cp "$here/dt-schema.known" "$work/tree/$known" 2> /dev/null || [ -n "${RECORD:-}" ]
cd "$work/tree"
python3 devices/check ${RECORD:+--record-dt-schema} jingpad-a1 "$work"
[ -z "${RECORD:-}" ] || cp "$known" "$RECORD"
