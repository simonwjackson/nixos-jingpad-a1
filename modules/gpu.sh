# shellcheck shell=bash
# jingpad-gpu.service (gpu.nix): start the GPU, and show a failure here and not in the
# first program that draws.
stop() { echo "<3>$*" >&2; exit 1; }

jingpad-gpu-files /dev/disk/by-partlabel/super "$ANDROID_FILES" ||
  stop "no GPU libraries in $ANDROID_FILES (docs/graphics.md)"

# Android libraries have absolute paths in them. A link of ours may change. Anything else
# belongs to somebody, for example a mounted Android system.
link() { # TARGET PATH
  mkdir -p "$(dirname "$2")"
  if [ -e "$2" ] && [ ! -L "$2" ]; then stop "$2 is there already and is not a link"; fi
  ln -sfnT "$1" "$2"
}
link "$ANDROID_FILES/system/lib64" /system/lib64
link "$ANDROID_FILES/vendor/lib64" /vendor/lib64
link "$ANDROID_CONFIG/build.prop" /system/build.prop
link "$ANDROID_CONFIG/powervr.ini" /vendor/etc/powervr.ini

modprobe pvrsrvkm

node=
for _ in $(seq 50); do
  for at in /sys/class/drm/renderD*; do
    [ -e "$at/device/driver" ] || continue
    [ "$(basename "$(readlink -f "$at/device/driver")")" = pvrsrvkm ] && node=/dev/dri/${at##*/}
  done
  [ -c "$node" ] && break
  sleep 0.2
done
[ -c "$node" ] || stop "pvrsrvkm made no render node in 10 s"

# The first open starts the firmware.
exec 3<> "$node"
sleep 2
status=/sys/kernel/debug/pvr/status
[ -r "$status" ] || stop "no $status: cannot tell whether the firmware runs"
if ! grep -Eq '^Driver Status: +OK$' "$status" || ! grep -Eq '^Firmware Status: +OK' "$status"; then
  head -5 "$status" >&2
  stop "the GPU's firmware did not start. Is rgx.fw.24.50.208.504 in /lib/firmware?"
fi
echo "PowerVR GPU ready on $node"
