# shellcheck shell=bash
# Load the GPU's kernel driver and start its firmware. The first open of the
# render node starts the firmware, so a failure shows here and not in the
# first program that draws.

modprobe pvrsrvkm

node=
for _ in $(seq 50); do
  for at in /sys/class/drm/renderD*; do
    [ -e "$at/device/driver" ] || continue
    [ "$(basename "$(readlink -f "$at/device/driver")")" = pvrsrvkm ] && node=/dev/dri/${at##*/}
  done
  [ -n "$node" ] && [ -c "$node" ] && break
  sleep 0.2
done
if [ ! -c "$node" ]; then
  echo "pvrsrvkm made no render node in 10 s" >&2
  exit 1
fi

exec 3<> "$node"
sleep 1

status=/sys/kernel/debug/pvr/status
if [ -r "$status" ]; then
  if ! grep -Eq '^Driver Status: +OK$' "$status" || ! grep -Eq '^Firmware Status: +OK' "$status"; then
    head -5 "$status" >&2
    echo "the GPU's firmware did not start: is rgx.fw.24.50.208.504 in the firmware path?" >&2
    exit 1
  fi
fi
echo "PowerVR GPU ready on $node"
