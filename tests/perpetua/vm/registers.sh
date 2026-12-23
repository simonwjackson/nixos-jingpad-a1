#!/usr/bin/env bash
# Start the proven kernel and this one in the virtual tablet in the same way, and compare
# every register that they write and what user space sees at the end.
#
# Usage: registers.sh PROVEN_IMAGE PROVEN_TREE IMAGE TREE RAMDISK OUT [uboot|kexec]
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
proven=$1 proven_tree=$2 image=$3 tree=$4 ramdisk=$5 out=$6 how=${7:-kexec}
words="ignore_loglevel loglevel=8 console=tty0 rdinit=/init panic=5 clk_ignore_unused pd_ignore_unused consoleblank=0 panel_jingpad_lattice.max_level=0 jp.bomb=120 vm.end=reboot"
mkdir -p "$out"
# Both get the same arguments. The maker of a boot image writes them into the tree.
start() { # name, image, tree
  dtc -q -I dtb -O dtb -p 4096 -o "$out/$1.dtb" "$3"
  fdtput -t s "$out/$1.dtb" /chosen bootargs ""
  bash "$here/start.sh" "$out/$1" "$how" "$2" "$out/$1.dtb" "$ramdisk" "$words" > "$out/$1.txt" 2>&1 ||
    { cat "$out/$1.txt"; exit 1; }
}
start proven "$proven" "$proven_tree"
start new "$image" "$tree"
# Supplies, amplifier lines, backlight, charger, memory heaps, inputs: "VM: " lines
# without the time, without what differs by design (version, drivers, addresses).
state() { sed -n 's/^\[[^]]*\] VM: \(\(regulator\|gpio\|backlight\|supply\|heaps\|drm\|input\) .*\)/\1/p' "$1/console.log"; }
state "$out/proven" > "$out/proven.state"
state "$out/new" > "$out/new.state"
[ "$(wc -l < "$out/new.state")" -gt 40 ] || { echo "user space reported too little"; exit 1; }
diff "$out/proven.state" "$out/new.state"
echo "registers: user space sees the same $(wc -l < "$out/new.state") supplies, lines and devices"
python3 "$here/compare-registers.py" "$out/proven/registers.log" "$out/new/registers.log" "$here/register-differences.txt"
