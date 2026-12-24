# An image for the partition "recovery" or "boot": the kernel, the ramdisk and the device
# tree with the command line in it (../../docs/boot-chain.md).
#
# `pkgs` is an x86_64-linux package set.
{
  pkgs,
  kernel,
  initramfs,
  dtb ? kernel.dtb,
  # Words for the kernel. U-Boot ignores the command line in the header of the image.
  kernelParams,
  partition ? "recovery",
  # Properties to change in the device tree: [ [ "/path" "property" "value" ] ... ].
  deviceTreeStrings ? [ ],
  # The same for numbers of 32 bits: [ [ "/path" "property" "544" ] ... ].
  deviceTreeNumbers ? [ ],
}:
let
  inherit (pkgs) lib;
  sizes = {
    recovery = 41943040;
    boot = 36700160;
  };
  # JingPad's own signing keys. They have been public for years, in the device tree of
  # LineageOS for this tablet. An unlocked bootloader does not check the signature, but
  # every image that has started on the tablet had one, so these have it too.
  keyHash = {
    recovery = "sha256-SNOZ+AsXAIJPG7IsXdwsKz/ij2UCsmfrdlnlkcgigEs=";
    boot = "sha256-6GCmBPtF/ULwpSkhYPUYBlwVciIVeawmp52oGq6HY4o=";
  };
  key = pkgs.fetchurl {
    url = "https://raw.githubusercontent.com/lineageos-on-jingpad/android_device_jingpad_jade/df92d0d59660b4630cf461bffa2cf57f7a3a9ac6/security/rsa4096_${partition}.pem";
    hash = keyHash.${partition};
  };
in
pkgs.runCommand "jingpad-a1-${partition}.img"
  {
    nativeBuildInputs = with pkgs; [
      android-tools
      dtc
      openssl
      python3
    ];
    passthru = {
      inherit
        kernel
        initramfs
        partition
        kernelParams
        ;
      size = sizes.${partition};
    };
  }
  ''
    install -m644 ${kernel}/dtbs/${dtb} dtb
    fdtput -t s dtb /chosen bootargs ${lib.escapeShellArg (lib.concatStringsSep " " kernelParams)}
    ${lib.concatMapStringsSep "\n" (
      change: "fdtput -t s dtb ${lib.escapeShellArgs change}"
    ) deviceTreeStrings}
    ${lib.concatMapStringsSep "\n" (
      change: "fdtput -t u dtb ${lib.escapeShellArgs change}"
    ) deviceTreeNumbers}
    mkbootimg --header_version 2 --pagesize 2048 --base 0 \
      --kernel_offset 0x00008000 --ramdisk_offset 0x05400000 \
      --second_offset 0x00f00000 --tags_offset 0x00000100 --dtb_offset 0x01f00000 \
      --os_version 10.0.0 --os_patch_level 2021-06 \
      --kernel ${kernel}/Image --ramdisk ${initramfs} --dtb dtb -o image
    size=$(stat -c %s image)
    if [ "$size" -gt $((${toString sizes.${partition}} - 69632)) ]; then
      echo "the image has $size bytes, too many for the partition ${partition}"; exit 1
    fi
    salt=$(sha256sum image)
    avbtool add_hash_footer --image image --partition_name ${partition} \
      --partition_size ${toString sizes.${partition}} --key ${key} \
      --algorithm SHA256_RSA4096 --salt "''${salt%% *}"
    python3 ${./check.py} image ${partition}
    cp image $out
  ''
