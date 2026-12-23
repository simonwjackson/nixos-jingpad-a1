# Write a boot image into the partition recovery or boot of this tablet, or compare.
#
#   jingpad-write-boot-image [--compare] [IMAGE] recovery|boot
#
# Without IMAGE it takes the one of the running system. It writes no other partition,
# checks what it can before the first byte, and reads everything back.
stop() {
  echo "STOP: $*" >&2
  exit 1
}

mode='write'
if [ "${1:-}" = --compare ]; then mode=compare; shift; fi
case $# in
  1) image=/run/current-system/jingpad-boot-image partition=$1 ;;
  2) image=$1 partition=$2 ;;
  *) stop "use: jingpad-write-boot-image [--compare] [IMAGE] recovery|boot" ;;
esac
case "$partition" in
  recovery) size=41943040 ;;
  boot) size=36700160 ;;
  *) stop "$partition is not recovery and not boot. This program never writes another partition" ;;
esac
# The tests give another directory.
target=${PARTITIONS:-/dev/disk/by-partlabel}/$partition
[ -e "$target" ] || stop "this computer has no partition $partition"

if [ "$mode" = compare ]; then
  if cmp -s "$image" "$target"; then
    echo "The partition $partition has the boot image of this system."
    exit 0
  fi
  echo "The partition $partition has another boot image than this system." >&2
  echo "With the old one the system starts too, but without the GPU, Wi-Fi and Bluetooth when the kernel changed." >&2
  echo "To write it: jingpad-write-boot-image $image $partition" >&2
  exit 1
fi

[ "$(id -u)" = 0 ] || stop "only root can write a partition"
[ "$(stat -Lc %s "$image")" = "$size" ] || stop "$image is not an image for $partition: it has another size"
[ "$(head -c 8 "$image")" = 'ANDROID!' ] || stop "$image is not a boot image"
# The footer says where the signature is, which names the partition.
[ "$(tail -c 64 "$image" | head -c 4)" = AVBf ] || stop "$image has no footer"
read -r at length < <(tail -c 64 "$image" | od -An -tu8 --endian=big -j20 -N16)
grep -aq "$partition" <(tail -c "+$((at + 1))" "$image" | head -c "$length") ||
  stop "$image was made for another partition"
[ "$(blockdev --getsize64 "$target" 2> /dev/null || stat -Lc %s "$target")" = "$size" ] ||
  stop "the partition $partition does not have $size bytes. Is this a JingPad A1?"
model=${MODEL:-/proc/device-tree/compatible}
grep -aq jingling,jingpad-a1 "$model" 2> /dev/null || stop "this is not a JingPad A1"

if cmp -s "$image" "$target"; then
  echo "The partition $partition has this image already."
  exit 0
fi
saved=/var/lib/jingpad/$partition-before.img
if [ ! -e "${SAVED:-$saved}" ]; then
  cp "$target" "${SAVED:-$saved}"
  echo "Saved what was there: ${SAVED:-$saved}"
fi
if [ -b "$target" ]; then
  blockdev --setrw "$target"
  trap 'blockdev --setro "$target"' EXIT
fi
dd if="$image" of="$target" bs=1M conv=notrunc,fsync status=none ||
  stop "the write failed. Do not restart. Run this command again"
[ ! -b "$target" ] || blockdev --flushbufs "$target"
cmp "$image" "$target" || stop "the partition has something else now. Do not restart. Run this command again"
echo "WRITTEN and compared: $partition"
if [ "$partition" = recovery ]; then
  echo "To start it: systemctl reboot --reboot-argument=recovery"
fi
