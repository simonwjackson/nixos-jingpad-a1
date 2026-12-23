# The user space of the virtual tablet: BusyBox and ./init.
{ pkgs }:
let
  busybox = pkgs.pkgsCross.aarch64-multiplatform.pkgsStatic.busybox;
in
pkgs.runCommand "jingpad-vm-ramdisk" { nativeBuildInputs = [ pkgs.cpio ]; } ''
  mkdir -p root/{bin,proc,sys,dev}
  cp ${busybox}/bin/busybox root/bin/
  cp ${./init} root/init
  chmod +x root/init
  find root -exec touch -h -d @0 {} +
  (cd root && find . -print0 | LC_ALL=C sort -z | cpio -0 -o -H newc --quiet --reproducible | gzip -9n) > $out
''
