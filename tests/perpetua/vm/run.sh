#!/usr/bin/env bash
# Start a kernel in the virtual tablet (jingpad.c), up to its own reset or power-off.
#
# Usage: run.sh OUT STATE IMAGE TREE.dtb RAMDISK [MACHINE_OPTIONS]
#
# STATE is a file next to this one without its ".state": what the kernel finds. OUT gets
# registers.log (every register that was written), console.log (the kernel's log, out
# of the persistent memory as the tablet's next system would read it), serial.log and
# seconds, the time that passed for the kernel.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=$1 state=$2 image=$3 tree=$4 ramdisk=$5 options=${6:-}
mkdir -p "$out"
rm -f "$out"/{registers.log,ram,console.log,serial.log}
cat "$here/common.state" "$here/$state.state" > "$out/state"
timeout "${VM_TIMEOUT:-1500}" "${QEMU:-qemu-system-aarch64}" \
  -M "jingpad,state=$out/state,log=$out/registers.log,ram-dump=$out/ram${options:+,$options}" \
  -accel tcg,thread=multi -m 8G -nodefaults -display none -no-reboot \
  -kernel "$image" -dtb "$tree" -initrd "$ramdisk" \
  -serial "file:$out/serial.log" || echo "qemu: exit status $?"
python3 "$here/console.py" "$out/ram" > "$out/console.log"
tail -n 3 "$out/registers.log"
