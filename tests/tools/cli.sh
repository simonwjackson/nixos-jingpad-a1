# The program jingpad as a person calls it. An adb that answers from a file, and no tablet.
#
# $GOOD = a good image for recovery, $OVERLAY = an overlay
set -u
failures=0
# expect CODE TEXT COMMAND...
expect() {
  local code=$1 text=$2 out got=0
  shift 2
  out=$(timeout 60 "$@" 2>&1 < /dev/null) || got=$?
  if [ "$got" = "$code" ] && grep -qF -- "$text" <<< "$out"; then
    echo "ok   $*"
  else
    echo "FAIL $* (code $got, wanted $code and: $text)"
    echo "$out" | head -20
    failures=$((failures + 1))
  fi
}
mkdir -p "$TMPDIR/tablet"
export TABLET=$TMPDIR/tablet
# answers KEY=VALUE...: what the tablet says
answers() {
  cat > "$TABLET/props" << 'PROPS'
ro.product.vendor.model=JingPad C1
ro.boot.hardware=ud710_3h10u
ro.build.display.id=1.0.0002.011
ro.boot.auto.chipid=UD710-AD
ro.boot.flash.locked=1
ro.boot.verifiedbootstate=green
PROPS
  echo 87 > "$TABLET/battery"
  for pair in "$@"; do
    [ "${pair%%=*}" = battery ] && echo "${pair#*=}" > "$TABLET/battery" && continue
    sed -i "/^${pair%%=*}=/d" "$TABLET/props"
    echo "$pair" >> "$TABLET/props"
  done
}
answers
expect 0 "READY TO UNLOCK" jingpad preflight
answers ro.boot.flash.locked=0 ro.boot.verifiedbootstate=orange
expect 0 "ALREADY UNLOCKED" jingpad preflight
answers ro.boot.hardware=other
expect 1 "this is not a JingPad A1" jingpad preflight
answers ro.build.display.id=1.0.0003.001
expect 1 "Everything here is known only for the ROM" jingpad preflight
answers battery=20
expect 1 "charge the battery" jingpad preflight
rm "$TABLET/props"
expect 1 "no devices" jingpad preflight

expect 1 "writes only recovery and boot" jingpad flash userdata "$GOOD"
expect 1 "writes only recovery and boot" jingpad flash vbmeta "$GOOD"
expect 1 "Android does not start any more" jingpad flash boot "$GOOD"
expect 1 "nothing was written" jingpad flash boot "$GOOD" --replace-android
expect 1 "nothing was written" jingpad flash recovery "$OVERLAY"
expect 1 "is not a stock image" jingpad flash recovery "$OVERLAY" --stock
expect 1 "is not the one of the stock ROM" jingpad flash recovery "$GOOD" --overlay "$OVERLAY"
expect 1 "0 devices in fastboot" jingpad flash recovery "$GOOD" --overlay "$OVERLAY"
expect 1 "is not a root image" jingpad install "$GOOD"
expect 1 "does not answer" jingpad --address 127.0.0.1 info
expect 1 "no rescue at" jingpad --address 127.0.0.1 wait --seconds 1
expect 1 "is not a ROM file and not a directory" jingpad firmware "$TMPDIR/none" "$TMPDIR/out"
expect 2 "usage" jingpad
exit $((failures > 0))
