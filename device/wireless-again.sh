# The Wi-Fi station ends when the firmware does not answer a command. The driver can open
# it twice per start of the tablet. When wlan0 has been gone for six seconds, open it
# again. After that Wi-Fi stays away until the next start.
chip=/sys/bus/pci/devices/0000:01:00.0
seen=0
gone=0
while [ -e /sys/module/jingpad_wcn ]; do
  if [ -e /sys/class/net/wlan0 ]; then
    seen=1
    gone=0
  elif [ $seen = 1 ]; then
    gone=$((gone + 1))
    if [ $gone -ge 3 ]; then
      opens=$(sed -n 's/.*wlan_opens=\([0-9]*\).*/\1/p' $chip/clients)
      if [ "${opens:-2}" -ge 2 ]; then
        echo "<3>Wi-Fi ended for the second time. It comes back with the next start of the tablet" >&2
        exit 0
      fi
      echo "<4>Wi-Fi ended. Opening it again: $(cat $chip/clients)" >&2
      echo 0 > $chip/wlan_client || true
      echo 1 > $chip/wlan_client
      seen=0
      gone=0
    fi
  fi
  sleep 2
done
