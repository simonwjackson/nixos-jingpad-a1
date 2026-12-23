#!/usr/bin/env bash
# Start the kernel in the virtual tablet in every way that the tablet will see, and
# check what it did to the PMIC, the panel and the amplifiers.
#
# Usage: check.sh IMAGE TREE.dtb RAMDISK OUT [UBOOT.dtb]
#
# UBOOT.dtb is a real tree from ../uboot-tree.sh. Without it ../uboot-tree.dts is used.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
image=$1 tree=$2 ramdisk=$3 out=$4 uboot=${5:-}
mkdir -p "$out"
if [ -z "$uboot" ]; then
  uboot=$out/uboot.dtb
  dtc -q -I dts -O dtb -o "$uboot" "$here/../uboot-tree.dts"
fi

fail() { echo "FAIL $run: $*" >&2; tail -n 25 "$out/$run/console.log" >&2 || true; exit 1; }
start() { run=$1; shift; echo "== $run"; bash "$here/start.sh" "$out/$run" "$@" > "$out/$run.txt" 2>&1 || fail "$(cat "$out/$run.txt")"; }
log() { grep -qF -- "$1" "$out/$run/console.log" || fail "the kernel did not say: $1"; }
not() { ! grep -E -- "$1" "$out/$run/console.log" || fail "the kernel said: $1"; }
reg() { grep -q -- " $1\$" "$out/$run/registers.log" || fail "no write: $1"; }
never() { ! grep -E -- "$1" "$out/$run/registers.log" || fail "a write that must not be: $1"; }
last() { # register, its last value
  local v
  v=$(sed -n "s/^[0-9.]* $1 = \([0-9a-f]*\).*/\1/p" "$out/$run/registers.log" | tail -n 1)
  [ "$((0x${v:-ffffffff}))" = "$(($2))" ] || fail "$1 is ${v:-never written}, not $2"
}
bits() { # register, mask, value of those bits at the end
  local v
  v=$(sed -n "s/^[0-9.]* $1 = \([0-9a-f]*\).*/\1/p" "$out/$run/registers.log" | tail -n 1)
  [ -n "$v" ] && [ $((0x$v & $2)) = $(($3)) ] || fail "$1 is ${v:-never written}, bits $2 are not $3"
}
at() { sed -n "s/^\([0-9.]*\) $1.*/\1/p" "$out/$run/registers.log" | head -n 1; }
between() { awk -v x="$1" -v a="$2" -v b="$3" 'BEGIN { exit !(x >= a && x <= b) }' || fail "$4: $1 s, not $2 to $3"; }

# The PMIC watchdog fired, and the bootloader will read "normal".
reset_normal() {
  reg "pmic watchdog reset, reset status 0x40"
  never 'pmic 1bac = 00f|pmic power off|pmic watchdog is locked'
}
# What must be true of every start that reaches user space.
healthy() {
  log "VM: init on 7.3.7"
  log "model JingLing JingPad A1"
  log "VM: cpus 0-7"
  not 'Internal error:|Kernel panic|Unable to handle|SError|BUG:|rcu_.*stall|soft lockup|failed to reserve memory for node .(audio|sipc|tos|sml|vdsp|scanout)'
  # Both speaker amplifiers were out of reset. They are outputs and low now, and
  # nothing raised them again.
  bits 'mmio 32070000' 0x800 0
  bits 'mmio 32070008' 0x800 0x800
  bits 'mmio 32070380' 0x8 0
  bits 'mmio 32070388' 0x8 0x8
  # The interrupt of the touch controller is off until its driver asks for it.
  reg "mmio 32070498 = 00000000"
  # The cap of the backlight is 0, and nothing sent a brightness above it.
  log "VM: backlight 0 0"
  never 'mmio 2040006c = 00..5139'
  # The charger was read and not written, and of the display supply only its switch.
  log "VM: supply sc2703_charger 1 Charging 500000"
  never 'sc2703 4c:'
  never 'sc2703 4b:(0[^8a]|[1-9a-f])'
  # The GPU's rail is on and its voltage is left alone.
  never 'pmic 1854'
  log "scanout@fb200000"
}
bomb_writes() { # $1 = seconds that jp.bomb asked for
  # Before any driver: the first writes of all are the ones of the bomb.
  sed -n 1p "$out/$run/registers.log" | grep -q 'pmic 1bac = 0040' || fail "something came before the time bomb"
  reg "$(printf 'pmic 0044 = %04x' $(($1 * 32768 >> 16)))"
}
bomb() {
  log "jingpad-bomb: PMIC watchdog resets the tablet in $1 s (ctrl 0xe)"
  bomb_writes "$1"
  log "watchdog SC2730 PMIC watchdog inactive timeout $1"
}

# 1. U-Boot with the vendor's tree. Nobody feeds the watchdog, so it ends the run.
start uboot-hang uboot "$image" "$uboot" "$ramdisk" "jp.bomb=120"
healthy
bomb 120
log "VM: handoff yes"
log "androidboot.mode=recovery"
not 'serialno|console=ttyS1'
log "ROC1 lit: DPU running in DPI mode"
log "inherited panel state: lit"
log "controller: vendor setup read back (was U-Boot's FIFO master)"
log "ROC1 lit takeover: brightness 0, display off, sleep in sent"
log "ROC1 lit takeover: DPU stopped, no VSYNC for 60 ms"
log "ROC1 lit takeover complete"
reg "sc2703 4b:08 = 00"
# The panel is in reset (line 50) and its supplies are off (60, 72, 73).
bits 'mmio 32070180' 0x1004 0
bits 'mmio 32070200' 0x300 0
reset_normal
between "$(at 'pmic watchdog reset')" 119 124 "the time bomb"

# 2. The other ends: each has to reach the PMIC.
start uboot-reboot uboot "$image" "$uboot" "$ramdisk" "jp.bomb=120 jp.stay=vm.end=reboot"
healthy
log "restart through the PMIC watchdog"
reset_normal
between "$(at 'pmic watchdog reset')" 4 100 "the restart"
start uboot-poweroff uboot "$image" "$uboot" "$ramdisk" "jp.bomb=120 jp.stay=vm.end=poweroff"
healthy
reg "pmic power off"
bits 'pmic 0048' 0xa 0
start uboot-panic uboot "$image" "$uboot" "$ramdisk" "jp.bomb=120 jp.stay=vm.end=panic"
log "Kernel panic - not syncing: sysrq triggered crash"
reset_normal
between "$(at 'pmic watchdog reset')" 4 100 "the restart after a panic"

# 3. User space takes the watchdog over, with a new deadline, and then stops.
start uboot-feed uboot "$image" "$uboot" "$ramdisk" "jp.bomb=120 jp.stay=vm.end=feed"
healthy
reg "pmic 0040 = 8000"
reg "pmic 0044 = 0002"
reset_normal
between "$(at 'pmic watchdog reset')" 4 100 "the deadline of user space"

# 4. The built-in tree in the boot image, as pkgs/boot-image of 7.3.6 does it.
start uboot-own uboot "$image" "$tree" "$ramdisk" "rdinit=/init clk_ignore_unused pd_ignore_unused panic=5 console=tty0 panel_jingpad_lattice.max_level=0 jp.bomb=120 vm.end=reboot"
healthy
log "VM: handoff no"
bomb 120
log "ROC1 lit takeover complete"
reset_normal

# 5. kexec from the vendor's system, which left the display off and a watchdog of 120 s.
start kexec kexec "$image" "$tree" "$ramdisk" "rdinit=/init clk_ignore_unused pd_ignore_unused panic=5 console=tty0 panel_jingpad_lattice.max_level=0 jp.bomb=240 vm.end=reboot"
healthy
log "VM: handoff no"
bomb 240
log "inherited panel state: off"
log "controller: vendor configuration"
not "ROC1 lit"
# VDDEMMCCORE, the 3.0 V of the flash. Bit 0 of 19a0 is its power-down. The vendor's kernel
# sets it before kexec, and the flash then answers from its boot ROM only, so this kernel
# has to clear it. It ends set here because the virtual tablet has no disk: the driver
# gives up and turns the supply off again, as 7.3.6 does. That it stays on with a disk
# is not tested here.
reg "pmic 19a0 = 0000"
last 'pmic 19a0' 1
reset_normal

# 6. kexec with the vendor's tree: the handoff without U-Boot.
start kexec-handoff kexec "$image" "$uboot" "$ramdisk" "lcd_name=lcd_rm69380_lattice_fpga_mipi_2k jp.stay=vm.end=reboot"
healthy
log "VM: handoff yes"
bomb 120
reset_normal

# 7. A tree that U-Boot's overlay has destroyed. Without the change in patch 0001 the
# kernel stops here for ever.
start destroyed destroyed "$image" "$uboot" "$ramdisk" "jp.bomb=120"
log "FDT handoff: no valid tree from the bootloader"
log "jingpad-bomb: PMIC watchdog resets the tablet in 120 s (ctrl 0xe)"
log "Kernel panic - not syncing"
reset_normal
between "$(at 'pmic watchdog reset')" 4 124 "the end of a start without a tree"

# 8. The vendor's tree with a panel that this tree is not for. The kernel keeps the
# vendor's tree, touches nothing that can harm, and the time bomb ends it.
dtc -q -I dtb -O dtb -o "$out/panel.dtb" "$uboot"
fdtput -t s "$out/panel.dtb" /chosen bootargs \
  "$(fdtget -t s "$uboot" /chosen bootargs | sed 's/lcd_rm69380_lattice_fpga_mipi_2k/lcd_of_another_tablet/')"
start unknown uboot "$image" "$out/panel.dtb" "$ramdisk" "jp.bomb=120"
# Only our tree names the memory that survives a reset. So there is no log of this start,
# and an empty one also shows that our tree was not taken. The registers are the proof.
[ ! -s "$out/$run/console.log" ] || fail "there is a log, so the handoff was taken"
bomb_writes 120
# No supply, no charger, no display supply, no GPIO line, no panel.
never 'pmic (18[3-9a-f]|19)|sc2703 |mmio 3207|mmio 2040'
reset_normal
between "$(at 'pmic watchdog reset')" 119 124 "the time bomb"
echo "vm: ok"
