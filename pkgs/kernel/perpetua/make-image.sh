#!/usr/bin/env bash
# Write a boot image with linux-perpetua for the JingPad A1.
#
# Usage: make-image.sh KERNEL_SOURCE STOCK_IMAGE IMAGE RAMDISK OUTPUT
#                      (--key KEY.pem | --unsigned) [--words "WORDS"]
#
# STOCK_IMAGE is the tablet's own `recovery` or `boot` partition. The new image has
# its header, its partition size and its device tree, which U-Boot knows how to fix up
# and to overlay. The kernel then boots the tree that is built into it
# (docs/perpetua.md). The stock image and the result hold the vendor's work: do not
# publish them.
#
# --words go in front of the arguments in the vendor's tree. The kernel keeps the ones
# that /chosen/fdt-handoff names. "jp.bomb=120" is always there: it also ends a start
# in which the kernel does not recognise the vendor's tree and keeps it.
#
# --key signs the image as the stock one is signed. JingLing's keys are public. An
# unlocked bootloader does not check the signature, but no image without one has been
# tried on a tablet.
set -euo pipefail
fail() { echo "make-image: $*" >&2; exit 1; }
[ $# -ge 6 ] || { sed -n '2,24s/^# \{0,1\}//p' "$0" >&2; exit 1; }
source=$1 stock=$2 image=$3 ramdisk=$4 output=$5
shift 5
key='' unsigned='' words=jp.bomb=120
while [ $# -gt 0 ]; do
  case $1 in
    --key) key=$2; shift 2 ;;
    --unsigned) unsigned=1; shift ;;
    --words) case " $2 " in *" jp.bomb="*) words=$2 ;; *) words="$words $2" ;; esac; shift 2 ;;
    *) fail "unknown option $1" ;;
  esac
done
[ -n "$key$unsigned" ] || fail "--key KEY.pem or --unsigned"
[ ! -e "$output" ] || fail "$output exists"

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
unpack_bootimg --boot_img "$stock" --out "$work/stock" > "$work/stock.txt"
model=$(fdtget -t s "$work/stock/dtb" / model)
fdtget -t s "$work/stock/dtb" / compatible | tr ' ' '\n' | grep -qx sprd,ud710 ||
  fail "$stock has the device tree of another tablet: $model"

cp "$work/stock/dtb" "$work/tree.dtb"
fdtput -t s "$work/tree.dtb" /chosen bootargs "$words $(fdtget -t s "$work/stock/dtb" /chosen bootargs)"

# Perpetua's tool keeps the header, the addresses and the partition size.
python3 "$source/devices/boot/android-v2" "$stock" "$image" "$ramdisk" "$work/image" --dtb "$work/tree.dtb"

size=$(stat -L -c %s "$stock")
name=$(avbtool info_image --image "$stock" | sed -n 's/^ *Partition Name: *//p' | head -1)
avbtool erase_footer --image "$work/image"
if [ -n "$key" ]; then
  # A salt that comes from the image, so that the same input gives the same bytes.
  avbtool add_hash_footer --image "$work/image" --partition_name "$name" --partition_size "$size" \
    --key "$key" --algorithm SHA256_RSA4096 --salt "$(sha256sum "$work/image" | cut -d' ' -f1)"
else
  truncate -s "$size" "$work/image"
fi
[ "$(stat -c %s "$work/image")" = "$size" ] || fail "the image is not as large as the partition"
cp "$work/image" "$output"
echo "$output: partition $name, $size bytes"
sha256sum "$output"
