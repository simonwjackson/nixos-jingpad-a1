# The ramdisk of every boot image: ../device/init and the static programs that it needs.
# It has no system and no modules, so a new system does not change it.
#
# `pkgs` packs (x86_64-linux), `tablet` is the package set of the tablet.
{ pkgs, tablet }:
let
  static = tablet.pkgsStatic;
  extents = static.callPackage ./extents { };
in
pkgs.runCommand "jingpad-a1-initramfs"
  {
    nativeBuildInputs = [ pkgs.cpio ];
    passthru = { inherit extents; };
  }
  ''
    mkdir -p root/{bin,etc,lib/jingpad}
    install -m755 ${../device/init} root/init
    install -m644 ${../device/functions} root/lib/jingpad/functions
    install -m755 ${../device/serve} root/lib/jingpad/serve
    install -m755 ${../device/jingpad} root/bin/jingpad
    install -m644 ${../device/udhcpd.conf} root/etc/udhcpd.conf
    install -m755 ${static.busybox}/bin/busybox root/bin/busybox
    install -m755 ${extents}/bin/jingpad-extents root/bin/
    install -m755 ${static.e2fsprogs.bin}/bin/{e2fsck,resize2fs} root/bin/
    # Wi-Fi's core is a part of the kernel and asks for this once, before NixOS is there.
    # Without an answer it refuses every country until the next start.
    install -Dm644 -t root/lib/firmware ${pkgs.wireless-regdb}/lib/firmware/regulatory.db{,.p7s}
    # Every command that the scripts use must be there.
    applets=$(tr '\0' '\n' < root/bin/busybox | grep -axE '[a-z0-9_]+')
    for applet in awk basename blockdev dd df e2fsck fallocate grep head ip killall losetup mount \
      reboot resize2fs sed setsid sha256sum stat switch_root tcpsvd telnetd tr udhcpd umount watchdog; do
      [ -e "root/bin/$applet" ] || grep -qx "$applet" <<< "$applets" || { echo "no $applet"; exit 1; }
    done
    # The kernel opens this for init before devtmpfs is there.
    mkdir root/dev
    find root -exec touch -h -d @0 {} +
    (
      cd root
      find . | LC_ALL=C sort | cpio -o -H newc --reproducible -R 0:0 --quiet
    ) | gzip -9n > $out
  ''
