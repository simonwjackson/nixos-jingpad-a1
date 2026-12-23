# The files of the stock system that the hardware needs (../docs/firmware.md). They are
# not in this repository and not in the Nix store. The first start takes them out of the
# tablet's own partitions, which stay read-only, and keeps them on the root.
#
# The kernel looks for firmware in the NixOS system first and in /lib/firmware second.
# /lib/firmware is a directory in memory: links to the files on the root, and the
# Bluetooth address of this one tablet, which nothing writes to the root.
{
  config,
  lib,
  pkgs,
  ...
}:
let
  cfg = config.hardware.jingpad-a1;
  extract = import ../tools/firmware.nix { inherit pkgs; };
in
{
  config = lib.mkIf cfg.enable {
    hardware.enableRedistributableFirmware = lib.mkDefault false;
    hardware.wirelessRegulatoryDatabase = lib.mkDefault true;
    environment.systemPackages = [ extract ];
    systemd.tmpfiles.rules = [
      "d /var/lib/jingpad 0755 root root -"
      "d /run/jingpad 0755 root root -"
      "L+ /lib/firmware - - - - /run/jingpad/firmware"
    ];
    systemd.services.jingpad-firmware = {
      description = "The firmware of the stock system, for the panel, the GPU, Wi-Fi and Bluetooth";
      wantedBy = [ "multi-user.target" ];
      # The panel asks for its file at the first picture.
      before = [
        "display-manager.service"
        "getty@tty1.service"
      ];
      after = [
        "systemd-tmpfiles-setup.service"
        "dev-disk-by\\x2dpartlabel-super.device"
        "dev-disk-by\\x2dpartlabel-prodnv.device"
      ];
      wants = [
        "dev-disk-by\\x2dpartlabel-super.device"
        "dev-disk-by\\x2dpartlabel-prodnv.device"
      ];
      path = with pkgs; [
        extract
        util-linux
      ];
      serviceConfig = {
        Type = "oneshot";
        RemainAfterExit = true;
        TimeoutStartSec = 180;
        # prodnv is mounted only here, and only for a moment.
        PrivateMounts = true;
      };
      script = builtins.readFile ../device/firmware.sh;
    };
  };
}
