# Load the driver, start the firmware, open Wi-Fi and then Bluetooth
# (../modules/wireless.nix).
chip=/sys/bus/pci/devices/0000:01:00.0
stop() {
  echo "<3>$*" >&2
  exit 1
}
[ "$(cat $chip/vendor 2> /dev/null)/$(cat $chip/device 2> /dev/null)" = 0x1db3/0x2355 ] ||
  stop "the chip is not on the PCIe bus. dmesg | grep -i pcie has the reason"
for file in wcnmodem.bin ini-1.bin ini-2.bin ini-3.bin ini-4.bin; do
  [ -e /lib/firmware/jingpad/sc2355/$file ] || stop "the firmware file $file is missing (docs/firmware.md)"
done
address=$(cat /run/jingpad/wifi-address) || stop "the tablet's Wi-Fi address is not known"
# The driver has the channels of the US and refuses another country.
iw reg set US
for _ in $(seq 20); do
  ! iw reg get | grep -q '^country US:' || break
  sleep 0.1
done
iw reg get | grep -q '^country US:' || stop "the kernel did not take the regulatory domain US"

# stage=8: Wi-Fi and Bluetooth together. daily=1: every channel, any number of connections.
modprobe jingpad_wcn cold_load=1 stage=8 daily=1 board_mac="$address" || stop "the driver did not load"
[ -w $chip/wlan_client ] || stop "the driver did not take the chip"
code=0
echo 1 > $chip/wlan_client || code=1
for _ in $(seq 100); do
  [ ! -L /sys/class/net/wlan0/phy80211 ] || break
  sleep 0.1
done
[ -L /sys/class/net/wlan0/phy80211 ] || { echo "<3>no Wi-Fi station came up" >&2; code=1; }
if [ -e /lib/firmware/jingpad/btmac.txt ] && echo 1 > $chip/bt_client; then
  for _ in $(seq 200); do
    [ ! -e /sys/class/bluetooth/hci0 ] || break
    sleep 0.1
  done
fi
[ -e /sys/class/bluetooth/hci0 ] || { echo "<3>no Bluetooth adapter came up" >&2; code=1; }
cat $chip/clients
exit $code
