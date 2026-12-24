#!/usr/bin/env bash
# device/touch.sh with a kernel log and an I2C bus made of files. TOUCH is the program.
set -euo pipefail
work=$(mktemp -d)
trap 'kill $(jobs -p) 2> /dev/null; rm -rf "$work"' EXIT
i2c=$work/i2c log=$work/log
mkdir -p "$i2c/devices/3-0010" "$i2c/drivers/i2c_hid_of_elan" "$work/bin"
: > "$log"
mkfifo "$i2c/drivers/i2c_hid_of_elan/"{bind,unbind}
# The kernel's side of the two files. It takes a bind only while the panel has power.
echo off > "$work/power"
exec 8<> "$i2c/drivers/i2c_hid_of_elan/bind" 9<> "$i2c/drivers/i2c_hid_of_elan/unbind"
(while read -r _ <&8; do
  [ ! -L "$i2c/devices/3-0010/driver" ] || continue # The kernel refuses a second bind.
  if [ "$(cat "$work/power")" = on ]; then ln -sfn x "$i2c/devices/3-0010/driver"; echo bound >> "$work/did"; else echo refused >> "$work/did"; fi
done) &
(while read -r _ <&9; do rm -f "$i2c/devices/3-0010/driver"; echo released >> "$work/did"; done) &
cat > "$work/bin/dmesg" << EOF
#!/usr/bin/env bash
if [ "\${1:-}" = --follow-new ]; then exec tail -n 0 -f "$log"; fi
cat "$log"
EOF
chmod +x "$work/bin/dmesg"
seen() { xargs echo < "$work/did"; }
expect() { # LINE...: what the kernel saw, in this order, within 10 seconds
  for _ in $(seq 100); do
    [ "$(seen)" != "$*" ] || { : > "$work/did"; return 0; }
    sleep 0.1
  done
  echo "wanted: $*; it was: $(seen)"
  exit 1
}
say() { echo "[ 1.0] sprd-drm-drv display-subsystem: [drm] $*" >> "$log"; }
: > "$work/did"

# Bound at the start of the kernel, as after a hand-over with the panel lit.
ln -s x "$i2c/devices/3-0010/driver"
PATH=$work/bin:$PATH I2C=$i2c STEP=0.2 bash -euo pipefail "$TOUCH" > "$work/out" 2>&1 &
sleep 1
expect
grep -q "waiting for the first picture" "$work/out"

echo on > "$work/power"
say "ROC1 D-PHY lock (before panel)"
expect released bound
echo "ok: the first picture binds it again, also when it was bound before"

say "ROC1 sample: dpi=50 te=50"
sleep 0.5
expect
echo off > "$work/power"
say "shutdown: GPIO rails and supplies inactive"
expect released
echo "ok: a dark panel has no driver"

# The supplies come a little after the line.
say "ROC1 D-PHY lock (before panel)"
sleep 0.5
echo on > "$work/power"
for _ in $(seq 50); do ! grep -q bound "$work/did" || break; sleep 0.1; done
grep -q refused "$work/did" && [ "$(tail -n 1 "$work/did")" = bound ]
: > "$work/did"
echo "ok: a wake binds it, and it tries again until the panel has its power"

kill %3
wait %3 2> /dev/null || true
PATH=$work/bin:$PATH I2C=$i2c STEP=0.2 bash -euo pipefail "$TOUCH" > "$work/out" 2>&1 &
expect released bound
echo "ok: a restart of the service looks at the past"
