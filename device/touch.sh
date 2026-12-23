# Bind the touch controller once the panel has power (../modules/panel.nix). At the start of
# the kernel it has none, does not answer, and has no driver after that. It waits for the
# first picture for as long as that takes.
device=3-0010
bus=/sys/bus/i2c
if [ ! -e $bus/devices/$device ]; then
  echo "<3>this device tree has no touchscreen" >&2
  exit 1
fi
lit() {
  for output in /sys/class/drm/card*-DSI-1; do
    [ "$(cat "$output/dpms")" = On ] && [ "$(cat "$output/enabled")" = enabled ] && return 0
  done
  return 1
}
until lit 2> /dev/null; do sleep 2; done
# The driver of the display says so when it has started the panel itself.
until dmesg | grep -qF 'ROC1 D-PHY lock (before panel)'; do sleep 1; done
sleep 1
if [ -L $bus/devices/$device/driver ]; then
  echo "the touchscreen has its driver already"
else
  echo $device > $bus/drivers/i2c_hid_of_elan/bind
  echo "the touchscreen has its driver now"
fi
