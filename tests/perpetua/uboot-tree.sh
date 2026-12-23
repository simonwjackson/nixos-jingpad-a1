#!/usr/bin/env bash
# Rebuild the device tree that U-Boot passes to the kernel, from a tablet's own
# images. The result is the vendor's work: keep it out of the repository.
#
# Usage: uboot-tree.sh BOOT_IMAGE DTBO_IMAGE OUTPUT.dtb [INITRD_SIZE]
#
# BOOT_IMAGE is a `boot` or `recovery` image, DTBO_IMAGE the `dtbo` partition. U-Boot
# takes the tree of the image, adds room for 128 KiB, writes the real memory size (the
# vendor's tree says 2 GiB), the ramdisk's place and its own words, and applies every
# entry of `dtbo`. It checks no result, so a tree that an entry does not fit is
# destroyed. That is an error here.
set -euo pipefail
image=$1 dtbo=$2 out=$3 size=${4:-2097152}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
unpack_bootimg --boot_img "$image" --out "$work/image" > /dev/null
dtc -q -I dtb -O dtb -p 131072 -o "$work/tree.dtb" "$work/image/dtb"

# The words of uboot-tree.dts that are not in the vendor's own arguments.
own=$(fdtget -t s "$work/tree.dtb" /chosen bootargs)
words=$(sed -n 's/^\t\tbootargs = ".*pcie_ports=compat \(.*\)";$/\1/p' "$(dirname "$0")/uboot-tree.dts")
[ -n "$words" ]
fdtput -t s "$work/tree.dtb" /chosen bootargs "$own $words"
fdtput -t x "$work/tree.dtb" /memory@80000000 reg 0 80000000 1 fffff000
fdtput -t x "$work/tree.dtb" /chosen linux,initrd-start 0 85500000
fdtput -t x "$work/tree.dtb" /chosen linux,initrd-end 0 "$(printf %x $((0x85500000 + size)))"

python3 - "$dtbo" "$work" <<'EOF'
import struct, sys
data = open(sys.argv[1], "rb").read()
magic, _, _, entry_size, count, first = struct.unpack_from(">6I", data)
assert magic == 0xD7B7AB1E, "not a dtbo image"
for i in range(count):
    size, offset = struct.unpack_from(">2I", data, first + i * entry_size)
    open(f"{sys.argv[2]}/overlay{i}.dtbo", "wb").write(data[offset : offset + size])
EOF
for overlay in "$work"/overlay*.dtbo; do
  fdtoverlay -i "$work/tree.dtb" -o "$work/next.dtb" "$overlay"
  mv "$work/next.dtb" "$work/tree.dtb"
done
cp "$work/tree.dtb" "$out"
echo "$out: $(fdtget -t s "$out" / model), $(stat -c %s "$out") bytes"
