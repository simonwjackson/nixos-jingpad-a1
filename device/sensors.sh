# Take over the session of the sensor hub (../modules/sensors.nix), and read four samples
# as a check. The word jp.hub-token= has the state of the session as the kernel before
# left it. The driver compares it with the queues and accepts it once per start.
stop() {
  echo "<3>$*" >&2
  exit 1
}
token=$(tr ' ' '\n' < /proc/cmdline | sed -n 's/^jp\.hub-token=//p')
pipe=$(dirname /sys/bus/platform/drivers/roc1-retained/*/adopt)
[ -e "$pipe/adopt" ] || stop "the driver of the sensor hub has no device"
sensor=
for device in /sys/bus/iio/devices/iio:device*; do
  [ "$(cat "$device/name")" != roc1-shub-accel ] || sensor=$device
done
[ -n "$sensor" ] || stop "there is no accelerometer"
echo "$token" | tr , ' ' > "$pipe/adopt" || stop "the hub is in another state than the token says"
for axis in accel_x accel_y accel_z timestamp; do echo 1 > "$sensor/scan_elements/in_${axis}_en"; done
echo 8 > "$sensor/buffer/length"
echo 1 > "$sensor/buffer/enable" || stop "the accelerometer did not start: $(cat "$pipe/session")"
bytes=$(timeout 3 dd if="/dev/${sensor##*/}" bs=24 count=4 2> /dev/null | wc -c)
echo 0 > "$sensor/buffer/enable"
[ "$bytes" = 96 ] || stop "the accelerometer gave $bytes bytes and not 96"
echo "the accelerometer works: $(cat "$pipe/session")"
