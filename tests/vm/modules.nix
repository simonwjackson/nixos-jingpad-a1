# Drivers for the other end of the USB cable, as modules for the finished kernel: a USB
# controller that is wired to a USB host in the same kernel (dummy_hcd), the network card
# that a computer sees, and a bridge to the network of QEMU. The order is the one in which
# they load.
{ pkgs, kernel }:
let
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
in
pkgs.runCommand "jingpad-a1-vm-modules"
  {
    nativeBuildInputs =
      kernel.nativeBuildInputs
      ++ (with pkgs; [
        elfutils
        openssl
      ]);
    buildInputs = kernel.buildInputs;
  }
  ''
    cp -r ${kernel.dev}/build obj
    chmod -R u+w obj
    kmake() { make -C ${kernel.source} O="$PWD/obj" ARCH=arm64 CROSS_COMPILE=${kernel.cross.targetPrefix} -j"$NIX_BUILD_CORES" "$@"; }
    cat >> obj/.config << 'EOF'
    CONFIG_USB_DUMMY_HCD=m
    CONFIG_USB_USBNET=m
    CONFIG_USB_NET_CDCETHER=m
    CONFIG_USB_NET_RNDIS_HOST=m
    CONFIG_BRIDGE=m
    # CONFIG_BRIDGE_IGMP_SNOOPING is not set
    # CONFIG_USB_BELKIN is not set
    # CONFIG_USB_ARMLINUX is not set
    EOF
    sed -i -E 's/^ +(CONFIG|#)/\1/' obj/.config
    kmake -s olddefconfig
    # A struct that changed would not fit the finished kernel.
    diff <(grep -v '=m$' obj/.config | grep ^CONFIG) <(grep ^CONFIG ${kernel}/config)
    kmake -s modules_prepare
    # The kernel exports what these need. There are no symbol versions to compare.
    kmake KBUILD_MODPOST_WARN=1 ${toString (map (name: "${name}.ko") names)}
    mkdir $out
    n=10
    for name in ${toString names}; do
      cp obj/$name.ko $out/$n-''${name##*/}.ko
      n=$((n + 1))
    done
  ''
