# Wi-Fi and Bluetooth: one chip, one firmware, one module (../pkgs/modules/jingpad-wcn).
{
  config,
  lib,
  pkgs,
  ...
}:
let
  cfg = config.hardware.jingpad-a1;
  module =
    if cfg.kernel.variant == "sleep" then
      cfg.build.modules.jingpad-wcn-sleep
    else
      cfg.build.modules.jingpad-wcn;
  tools = with pkgs; [
    iw
    kmod
  ];
in
{
  options.hardware.jingpad-a1.wireless.enable = lib.mkOption {
    type = lib.types.bool;
    default = true;
    description = ''
      Wi-Fi and Bluetooth. The driver knows the channels of the US only: 1 to 11, 36 to 48
      and 149 to 165. Where these are not allowed, turn it off.
    '';
  };

  config = lib.mkIf (cfg.enable && cfg.wireless.enable) {
    boot.extraModulePackages = [ module ];
    # Its start needs the address of the tablet and an order, so not udev but a service
    # loads it.
    boot.blacklistedKernelModules = [ "jingpad_wcn" ];

    systemd.services.jingpad-wireless = {
      description = "Start the Wi-Fi and Bluetooth chip";
      wantedBy = [ "multi-user.target" ];
      requires = [ "jingpad-firmware.service" ];
      after = [ "jingpad-firmware.service" ];
      # At a shutdown the driver goes after both managers.
      before = [
        "NetworkManager.service"
        "bluetooth.service"
      ];
      path = tools;
      serviceConfig = {
        Type = "oneshot";
        RemainAfterExit = true;
        TimeoutStartSec = 90;
      };
      # The firmware starts once per start of the tablet.
      restartIfChanged = false;
      script = builtins.readFile ../device/wireless-start.sh;
      preStop = builtins.readFile ../device/wireless-stop.sh;
    };
    systemd.services.jingpad-wireless-again = {
      description = "Open the Wi-Fi station once more after it failed";
      wantedBy = [ "multi-user.target" ];
      requires = [ "jingpad-wireless.service" ];
      after = [ "jingpad-wireless.service" ];
      restartIfChanged = false;
      script = builtins.readFile ../device/wireless-again.sh;
    };

    networking.networkmanager = {
      enable = lib.mkDefault true;
      # The station has the one address of the tablet, and no command to save power.
      wifi.scanRandMacAddress = lib.mkDefault false;
      wifi.macAddress = lib.mkDefault "permanent";
      wifi.powersave = lib.mkDefault false;
    };
    # The name of the kernel. udev would make wlp1s0 of it.
    systemd.network.links."10-jingpad-wireless" = {
      matchConfig.Driver = "jingpad_wcn";
      linkConfig.Name = "wlan0";
    };
    hardware.bluetooth.enable = lib.mkDefault true;
  };
}
