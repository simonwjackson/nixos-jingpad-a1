# Checks of the linux-perpetua kernel that need no tablet (../../docs/perpetua.md).
# `pkgs` is an x86_64-linux package set, `kernel` the one of ../../pkgs/kernel/perpetua,
# and `proven` the one of ../../pkgs/kernel.
{
  pkgs,
  kernel,
  proven,
}:
let
  inherit (pkgs) lib;
  tree = "${kernel}/dtbs/${kernel.dtb}";
  qemu = import ./vm/qemu.nix { inherit pkgs; };
  ramdisk = import ./vm/ramdisk.nix { inherit pkgs; };
  tools = with pkgs; [
    dtc
    gcc
    python3
  ];
  check =
    name: inputs: text:
    pkgs.runCommand "check-perpetua-${name}" { nativeBuildInputs = tools ++ inputs; } ''
      cp -r ${./.} tests
      chmod -R u+w tests
      ${text}
    '';
in
{
  # The built-in tree against the one that ran on the tablet, every regulator included.
  tree = check "tree" [ ] ''
    dtc -q -I dts -O dtb -o proven.dtb ${../kernel/reference/daily.dts}
    python3 ${../kernel/compare-dtb.py} proven.dtb ${tree} tests/tree-differences.txt | tee $out
  '';

  # What the kernel makes of the tree that U-Boot passes.
  handoff = check "handoff" [ ] ''
    bash tests/check-handoff.sh ${kernel.source} ${tree} ${kernel}/Image | tee $out
  '';

  # Perpetua's own rules for a device, with the bindings.
  device = check "device" [ pkgs.python3Packages.dtschema ] ''
    bash tests/check-device.sh ${kernel.source} ${kernel} ${kernel.dtb} | tee $out
  '';

  # Whole starts in the virtual tablet, up to a user space and through each end.
  vm = check "vm" [ qemu ] ''
    bash tests/vm/check.sh ${kernel}/Image ${tree} ${ramdisk} "$PWD/runs" | tee $out
  '';

  # The same start with both kernels: the same writes to the hardware.
  registers = check "registers" [ qemu ] ''
    for how in kexec uboot; do
      bash tests/vm/registers.sh ${proven}/Image ${proven}/dtbs/${proven.dtb} \
        ${kernel}/Image ${tree} ${ramdisk} "$PWD/runs-$how" $how | tee -a $out
    done
  '';
}
