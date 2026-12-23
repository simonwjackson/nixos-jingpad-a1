#!/usr/bin/env bash
# Run the kernel's own device tree handoff on this computer, with the tree that U-Boot
# passes and with the starts that must not take it.
#
# Usage: check-handoff.sh KERNEL_SOURCE BUILTIN.dtb IMAGE [UBOOT.dtb]
#
# UBOOT.dtb is a real tree (uboot-tree.sh, or /sys/firmware/fdt of the vendor's
# system). Without it only the short one in uboot-tree.dts is used.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
source=$1 builtin=$2 image=$3 real=${4:-}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

fail() { echo "handoff: $*" >&2; exit 1; }
# $1 = expected exit status of Perpetua's test, then its arguments
run() {
  local want=$1 code=0
  shift
  sh "$source/devices/handoff/test" "$@" > "$work/log" 2>&1 || code=$?
  [ "$code" = "$want" ] || { cat "$work/log"; fail "exit status $code, not $want: $*"; }
}
arg() { case " $1 " in *" $2 "*) true ;; *) false ;; esac; }

# U-Boot copies the Image as it is to 0x80080000. It ends where image_size says.
start=0x80080000
size=$(od -An -t u8 -j 16 -N 8 "$image" | tr -d ' ')
end=$(printf '0x%x' $((start + size)))
own=$(fdtget -t s "$builtin" /chosen bootargs)

dtc -q -I dts -O dtb -p 4096 -o "$work/short.dtb" "$here/uboot-tree.dts"
trees=("$work/short.dtb")
[ -z "$real" ] || trees+=("$real")
for tree in "${trees[@]}"; do
  # 1. The tree of U-Boot: the built-in tree boots, with U-Boot's ramdisk and memory.
  run 0 "$builtin" "$tree" "$start" "$end" "$work/out.dtb"
  [ "$(fdtget -t s "$work/out.dtb" / model)" = "JingLing JingPad A1" ] || fail "wrong model"
  for p in linux,initrd-start linux,initrd-end; do
    [ "$(fdtget -t x "$work/out.dtb" /chosen $p)" = "$(fdtget -t x "$tree" /chosen $p)" ] || fail "$p is lost"
  done
  [ "$(fdtget -t x "$work/out.dtb" /memory@80000000 reg)" = "0 80000000 1 fffff000" ] || fail "the memory changed"
  args=$(fdtget -t s "$work/out.dtb" /chosen bootargs)
  case "$args" in "$own"*) ;; *) fail "the built-in arguments are not first" ;; esac
  arg "$args" "jp.bomb=120" || fail "no time bomb"
  # The vendor's own words must not reach this kernel, nor a serial number.
  for word in loglevel=1 init=/init root=/dev/raw0 console=ttyS1,115200n8; do
    ! arg "$args" "$word" || fail "$word of the vendor's tree is kept"
  done
  case "$args" in *serialno*) fail "a serial number is kept" ;; esac
  [ ${#args} -lt 2048 ] || fail "the command line is too long"
  # Every reservation of the vendor stays one.
  dtc -q -I dtb -O dts "$work/out.dtb" | sed -n 's|^/memreserve/[[:space:]]*||p' | tr -s '\t ' ' ' > "$work/rsv"
  for r in $(fdtget -l "$tree" /reserved-memory); do
    set -- $(fdtget -t x "$tree" "/reserved-memory/$r" reg)
    grep -qi "^0x0*$(printf '%x%08x' "0x$1" "0x$2" | sed 's/^0*//') 0x0*$4;" "$work/rsv" || fail "$r is not reserved"
  done
  echo "handoff: ok, $(wc -l < "$work/rsv") reservations, $(basename "$tree")"
done
tree=${trees[-1]}

# 2. Words that the maker of a boot image puts into the vendor's tree are kept.
cp "$work/short.dtb" "$work/words.dtb"
fdtput -t s "$work/words.dtb" /chosen bootargs \
  "jp.bomb=60 panel_jingpad_lattice.max_level=5 $(fdtget -t s "$work/short.dtb" /chosen bootargs)"
run 0 "$builtin" "$work/words.dtb" "$start" "$end" "$work/out.dtb"
args=$(fdtget -t s "$work/out.dtb" /chosen bootargs)
case "$args" in "$own androidboot.mode=recovery jp.bomb=60 panel_jingpad_lattice.max_level=5") ;; *) fail "kept words: $args" ;; esac

# 3. Another panel, another board: this tree must not drive it.
sed 's/lcd_rm69380_lattice_fpga_mipi_2k/lcd_of_another_tablet/' "$here/uboot-tree.dts" | dtc -q -I dts -O dtb -o "$work/panel.dtb" -
run 2 "$builtin" "$work/panel.dtb" "$start" "$end"
sed 's/"sprd,ud710_3h10u", "sprd,ud710"/"sprd,ums9230"/' "$here/uboot-tree.dts" | dtc -q -I dts -O dtb -o "$work/soc.dtb" -
run 2 "$builtin" "$work/soc.dtb" "$start" "$end"

# 4. The built-in tree itself, from kexec or from a boot image that carries it. It is
# kept as it is, with the arguments that it brings. U-Boot adds its own to them.
dtc -q -I dtb -O dtb -p 131072 -o "$work/own.dtb" "$builtin"
uboot=$(fdtget -t s "$work/short.dtb" /chosen bootargs | sed 's/.*pcie_ports=compat //')
for words in "rdinit=/init jp.bomb=240 jp.stay=10" "rdinit=/init jp.bomb=120 $uboot"; do
  fdtput -t s "$work/own.dtb" /chosen bootargs "$words"
  run 0 "$builtin" "$work/own.dtb" 0x80000000 "$(printf '0x%x' $((0x80000000 + size)))" "$work/out.dtb"
  [ "$(fdtget -t s "$work/out.dtb" /chosen bootargs)" = "$words" ] || fail "the arguments of our own tree are not kept"
done

# 5. A tree of this tablet that cannot be handed off: no ramdisk, or a kernel outside
# the memory. The built-in tree boots alone, with the time bomb.
cp "$work/short.dtb" "$work/broken.dtb"
fdtput -d "$work/broken.dtb" /chosen linux,initrd-start
run 3 "$builtin" "$work/broken.dtb" "$start" "$end"
run 3 "$builtin" "$work/short.dtb" 0x70000000 0x72000000
echo "handoff: other boards, kexec and broken trees behave as they should"
