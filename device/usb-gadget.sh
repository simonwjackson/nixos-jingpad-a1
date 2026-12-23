# The tablet's end of the USB cable (../modules/usb-gadget.nix). The ramdisk has made it
# in most cases (init). Then this only gives the port its address. It can run again, and
# changes nothing on a gadget that works.
gadget=/sys/kernel/config/usb_gadget/jingpad
# The same values as in the ramdisk (functions), so the computer sees one device.
address=172.16.42.1
host_mac=02:a1:00:00:00:01
device_mac=02:a1:00:00:00:02
product="JingPad A1"

give_address() {
  # networkd gives the same address, but it can come minutes later, or not at all.
  ip address replace "$address/24" dev usb0
  ip link set usb0 up
}

if [ -e "$gadget/UDC" ] && [ -n "$(cat "$gadget/UDC")" ]; then
  give_address
  echo "already on $(cat "$gadget/UDC")"
  exit 0
fi

mkdir -p "$gadget"
cd "$gadget"
mkdir -p strings/0x409 configs/c.1/strings/0x409
echo 0x1d6b > idVendor
echo 0x0104 > idProduct
echo jingpad-a1 > strings/0x409/serialnumber
echo NixOS > strings/0x409/manufacturer
echo "$product" > strings/0x409/product
echo "RNDIS + ACM" > configs/c.1/strings/0x409/configuration
if [ ! -d functions/rndis.usb0 ]; then
  mkdir functions/rndis.usb0
  echo "$host_mac" > functions/rndis.usb0/host_addr
  echo "$device_mac" > functions/rndis.usb0/dev_addr
fi
mkdir -p functions/acm.usb0
for function in rndis.usb0 acm.usb0; do
  # configfs takes a relative target from the current directory, unlike other filesystems.
  [ -L "configs/c.1/$function" ] || ln -s "$gadget/functions/$function" "configs/c.1/$function"
done

# The controller can come after this program. After a minute this fails, and systemd
# tries again.
for _ in $(seq 60); do
  for controller in /sys/class/udc/*; do
    [ -e "$controller" ] || continue
    echo "${controller##*/}" > UDC
    give_address
    echo "the cable is on ${controller##*/}"
    exit 0
  done
  sleep 1
done
echo "no USB device controller after 60 seconds" >&2
exit 1
