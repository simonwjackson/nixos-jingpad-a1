# Fill /lib/firmware (../modules/firmware.nix).
#   /var/lib/jingpad/firmware   the files of the stock system, on the root
#   /run/jingpad/firmware       links to them, and btmac.txt
#   /run/jingpad/wifi-address   for jingpad-wireless
store=/var/lib/jingpad/firmware
memory=/run/jingpad/firmware
umask 077
mkdir -p "$store" /run/jingpad

# Every file has one good hash, so this also repairs a damaged one. It is quick when all
# are there. What is missing stops only the part that needs it.
if ! jingpad-firmware /dev/disk/by-partlabel "$store"; then
  echo "<4>Some files are missing. The parts of the tablet that need them stay off (docs/firmware.md)." >&2
fi

rm -rf "$memory"
mkdir -p "$memory/jingpad"
(cd "$store" && find . -type f ! -name '*.new') | while IFS= read -r file; do
  mkdir -p "$memory/$(dirname "$file")"
  ln -s "$store/${file#./}" "$memory/$file"
done

# The factory wrote the addresses of this tablet into prodnv, and nothing brings that
# partition back. The ramdisk made it read-only. noload: the journal stays as it is.
part=/dev/disk/by-partlabel/prodnv
if [ "$(blockdev --getro "$part")" = 1 ]; then
  mkdir -p /run/jingpad/prodnv
  if mount -t ext4 -o ro,noload,nodev,nosuid,noexec "$part" /run/jingpad/prodnv; then
    for pair in btmac.txt:firmware/jingpad/btmac.txt wifimac.txt:wifi-address; do
      from=/run/jingpad/prodnv/${pair%%:*}
      if [ "$(head -c 17 "$from" 2> /dev/null | grep -Ecx '([[:xdigit:]]{2}:){5}[[:xdigit:]]{2}')" = 1 ]; then
        head -c 17 "$from" > "/run/jingpad/${pair#*:}"
      else
        echo "<4>prodnv has no address in ${pair%%:*}" >&2
      fi
    done
    umount /run/jingpad/prodnv
  fi
else
  echo "<3>prodnv can be written, so it is not mounted. Did the ramdisk of this repository start the system?" >&2
fi
echo "$(find "$memory" -type l -o -type f | wc -l) files in $memory"
