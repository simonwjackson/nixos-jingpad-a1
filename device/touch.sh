# The touch controller gets its power with the panel (../modules/panel.nix). Without power it
# does not answer, and after each new power it needs its driver bound again: the first
# picture, a session that takes the display over, and every wake from a dark screen. So this
# follows the display driver's own words in the kernel log, and takes the driver away while
# the panel is off.
#
# The tests give other directories.
bus=${I2C:-/sys/bus/i2c}
device=3-0010
driver=$bus/drivers/i2c_hid_of_elan
on='ROC1 D-PHY lock (before panel)'
off='GPIO rails and supplies inactive'
if [ ! -e "$bus/devices/$device" ]; then
  echo "<3>this device tree has no touchscreen" >&2
  exit 3 # The service does not try again.
fi

bound() { [ -L "$bus/devices/$device/driver" ]; }
release() { if bound; then echo $device > "$driver/unbind" || true; fi; }
bind_again() {
  release
  # The line comes before the panel's supplies are up, which takes most of a second.
  for _ in 1 2 3 4 5; do
    sleep "${STEP:-1}"
    if echo $device > "$driver/bind" 2> /dev/null && bound; then
      echo "the touchscreen has its driver"
      return
    fi
  done
  echo "<3>the touchscreen does not answer, 5 seconds after the panel got its power" >&2
}

# The follower first, so that nothing is lost between it and the look at the past.
dmesg --follow-new | {
  case "$(dmesg | grep -F -e "$on" -e "$off" | tail -n 1)" in
    *"$on"*) bind_again ;;
    *) echo "waiting for the first picture" ;;
  esac
  while IFS= read -r line; do
    case "$line" in
      *"$on"*) bind_again ;;
      *"$off"*) release ;;
    esac
  done
}
echo "<3>the kernel log ended" >&2
exit 1
