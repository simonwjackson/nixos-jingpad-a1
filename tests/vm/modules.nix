# Drivers for the other end of the USB cable, as modules for the finished kernel: a USB
# controller that is wired to a USB host in the same kernel (dummy_hcd), the network card
# that a computer sees, and a bridge to the network of QEMU. The order is the one in which
# they load.
{ pkgs, kernel }:
import ../../pkgs/modules/in-tree.nix {
  inherit pkgs kernel;
  names = [
    "drivers/usb/gadget/udc/dummy_hcd"
    "drivers/net/mii"
    "drivers/net/usb/usbnet"
    "drivers/net/usb/cdc_ether"
    "drivers/net/usb/rndis_host"
    "net/llc/llc"
    "net/802/stp"
    "net/bridge/bridge"
  ];
  options = [
    "USB_DUMMY_HCD"
    "USB_USBNET"
    "USB_NET_CDCETHER"
    "USB_NET_RNDIS_HOST"
    "BRIDGE"
    "!BRIDGE_IGMP_SNOOPING"
    "!USB_BELKIN"
    "!USB_ARMLINUX"
  ];
}
