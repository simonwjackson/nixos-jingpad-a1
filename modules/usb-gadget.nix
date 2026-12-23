# The way in over the USB cable: the tablet is a network card with a fixed address and a
# DHCP server, and a serial port. The ramdisk makes it (../device/init) before it looks at
# the storage, and it stays when NixOS starts. This service gives the port its address
# without waiting for anything, and it makes the gadget again when it is gone.
{
  config,
  lib,
  pkgs,
  ...
}:
let
  cfg = config.hardware.jingpad-a1;
  # The ramdisk has the same values (../device/functions), and tests/ compares them.
  address = "172.16.42.1";
  configure = pkgs.writeShellApplication {
    name = "jingpad-usb";
    runtimeInputs = with pkgs; [
      coreutils
      iproute2
    ];
    text = builtins.readFile ../device/usb-gadget.sh;
  };
in
{
  options.hardware.jingpad-a1.usbGadget = {
    enable = lib.mkOption {
      type = lib.types.bool;
      default = true;
      description = ''
        The USB network (interface usb0, address 172.16.42.1) and the serial port on the
        USB-C port. The firewall opens the ports of services.openssh on it, and DHCP. The
        computer gets an address but no route and no DNS server, so its internet
        connection stays.
      '';
    };
    serialLogin = lib.mkOption {
      type = lib.types.bool;
      default = false;
      description = ''
        A login prompt on the serial port (/dev/ttyACM0 on the computer). It asks for a
        password, so a system with SSH keys only does not need it. The rescue uses this
        port too, whatever this says.
      '';
    };
  };

  config = lib.mkIf cfg.enable (
    lib.mkMerge [
      (lib.mkIf cfg.usbGadget.enable {
        systemd.services.jingpad-usb = {
          description = "USB network and serial port to a computer";
          wantedBy = [ "multi-user.target" ];
          after = [ "sys-kernel-config.mount" ];
          requires = [ "sys-kernel-config.mount" ];
          unitConfig.StartLimitIntervalSec = 0;
          # A restart cuts the SSH connection that does the switch.
          restartIfChanged = false;
          serviceConfig = {
            Type = "oneshot";
            RemainAfterExit = true;
            ExecStart = lib.getExe configure;
            TimeoutStartSec = 90;
            Restart = "on-failure";
            RestartSec = 5;
          };
        };

        # DHCP for the computer. SSH works without it.
        systemd.network = {
          enable = true;
          wait-online.enable = lib.mkDefault false;
          networks."10-jingpad-usb" = {
            matchConfig.Name = "usb0";
            address = [ "${address}/24" ];
            networkConfig = {
              DHCPServer = true;
              # Without this networkd takes the address away each time the computer's
              # end goes down.
              ConfigureWithoutCarrier = true;
              IPv6AcceptRA = false;
            };
            dhcpServerConfig = {
              PoolOffset = 10;
              PoolSize = 20;
              EmitDNS = false;
              EmitRouter = false;
            };
            linkConfig.RequiredForOnline = false;
          };
        };
        networking.networkmanager.unmanaged = [ "usb0" ];
        networking.firewall.interfaces.usb0 = {
          allowedUDPPorts = [ 67 ];
          allowedTCPPorts = lib.mkIf config.services.openssh.enable config.services.openssh.ports;
        };
      })

      (lib.mkIf (cfg.usbGadget.enable && cfg.usbGadget.serialLogin) {
        # The prompt starts when the port appears. An instance in wantedBy would start
        # before it is there and never again.
        services.udev.extraRules = ''
          SUBSYSTEM=="tty", KERNEL=="ttyGS0", TAG+="systemd", ENV{SYSTEMD_WANTS}+="serial-getty@ttyGS0.service"
        '';
        # No TTY reset. Until a computer opens the port, a write to it blocks, and systemd
        # holds the lock of /dev/console while it resets a terminal. That stops every later
        # unit with a terminal, and at the shutdown systemd itself.
        #
        # NixOS gives this file the name of the drop-in of the template, which it then
        # hides, so it repeats the program of the template.
        systemd.services."serial-getty@ttyGS0" = {
          overrideStrategy = "asDropin";
          restartIfChanged = false;
          serviceConfig = {
            TTYReset = false;
            ExecStart = config.systemd.services."serial-getty@".serviceConfig.ExecStart;
          };
        };
      })

      (lib.mkIf (!cfg.usbGadget.enable) {
        warnings = [
          ''
            hardware.jingpad-a1.usbGadget.enable is false. The screen is dark after a start,
            so without Wi-Fi nobody can reach the tablet.
          ''
        ];
      })
    ]
  );
}
