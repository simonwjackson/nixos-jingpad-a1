# device/write-boot-image.sh on a tablet made of files.
#
# $WRITE = the program, $GOOD = an image for recovery
set -u
failures=0
export PARTITIONS=$TMPDIR/partitions SAVED=$TMPDIR/saved MODEL=$TMPDIR/model
mkdir -p "$PARTITIONS"
printf 'jingling,jingpad-a1\0sprd,ud710\0' > "$MODEL"
fresh() {
  rm -f "$SAVED" "$PARTITIONS"/*
  head -c 41943040 /dev/zero | tr '\0' r > "$PARTITIONS/recovery"
  head -c 36700160 /dev/zero | tr '\0' b > "$PARTITIONS/boot"
  sha256sum "$PARTITIONS"/* > "$TMPDIR/sums"
}
# expect CODE TEXT changed|same COMMAND...
expect() {
  local code=$1 text=$2 state=$3 out got=0 now=same
  shift 3
  out=$("$@" 2>&1) || got=$?
  sha256sum --quiet -c "$TMPDIR/sums" > /dev/null 2>&1 || now=changed
  if [ "$got" = "$code" ] && [ "$now" = "$state" ] && grep -qF -- "$text" <<< "$out"; then
    echo "ok   $text"
  else
    echo "FAIL $* (code $got, partitions $now)"
    echo "$out"
    failures=$((failures + 1))
  fi
}
fresh
expect 1 "is not recovery and not boot" same "$WRITE" "$GOOD" userdata
expect 1 "is not recovery and not boot" same "$WRITE" "$GOOD" ../recovery
expect 1 "it has another size" same "$WRITE" "$GOOD" boot
head -c 41943040 /dev/zero > "$TMPDIR/zero"
expect 1 "is not a boot image" same "$WRITE" "$TMPDIR/zero" recovery
{ printf 'ANDROID!'; head -c 41943032 /dev/zero; } > "$TMPDIR/nofooter"
expect 1 "has no footer" same "$WRITE" "$TMPDIR/nofooter" recovery
echo other > "$MODEL"
expect 1 "this is not a JingPad A1" same "$WRITE" "$GOOD" recovery
printf 'jingling,jingpad-a1\0' > "$MODEL"
truncate -s 1M "$PARTITIONS/recovery"
sha256sum "$PARTITIONS"/* > "$TMPDIR/sums"
expect 1 "does not have 41943040 bytes" same "$WRITE" "$GOOD" recovery
rm "$PARTITIONS/recovery"
sha256sum "$PARTITIONS"/* > "$TMPDIR/sums"
expect 1 "has no partition recovery" same "$WRITE" "$GOOD" recovery
fresh
expect 1 "has another boot image than this system" same "$WRITE" --compare "$GOOD" recovery
expect 0 "WRITTEN and compared: recovery" changed "$WRITE" "$GOOD" recovery
cmp "$GOOD" "$PARTITIONS/recovery" || failures=$((failures + 1))
[ "$(head -c 3 "$SAVED")" = rrr ] || { echo "FAIL the old image is not saved"; failures=$((failures + 1)); }
expect 0 "has the boot image of this system" changed "$WRITE" --compare "$GOOD" recovery
expect 0 "has this image already" changed "$WRITE" "$GOOD" recovery
printf x | dd of="$PARTITIONS/recovery" bs=1 seek=99 conv=notrunc status=none
expect 0 "WRITTEN and compared" changed "$WRITE" "$GOOD" recovery
[ "$(head -c 3 "$SAVED")" = rrr ] || { echo "FAIL the first saved image is lost"; failures=$((failures + 1)); }
exit $((failures > 0))
