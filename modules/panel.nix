# The panel and the touchscreen on it (../docs/recovery.md, "The screen").
#
# The panel is an OLED, which keeps a picture that stands still for hours. So the limit for
# its brightness is 0 after every start, and this module raises it only when you say so.
{
  config,
  lib,
  pkgs,
  ...
}:
let
  cfg = config.hardware.jingpad-a1;
  light = pkgs.writeShellApplication {
    name = "jingpad-light";
    runtimeInputs = [
      config.systemd.package
      pkgs.coreutils
    ];
    text = ''
      REST=${toString cfg.panel.maxLevel}
      ${builtins.readFile ../device/light.sh}
    '';
  };
in
{
  options.hardware.jingpad-a1.panel.maxLevel = lib.mkOption {
    type = lib.types.ints.between 0 40;
    default = 0;
    description = ''
      The highest brightness, 0 to 40 of the vendor's 255 steps. 0 is dark: the panel runs
      and shows black. Every test on the tablet ran with 0, so nobody has seen a picture
      of this kernel yet. The limit of 40 is the driver's, and a normal picture for a room.

      Raise it for the first time by hand, while you look at the panel:
      `jingpad-light 10 5` is level 10 for 5 minutes. With this option the panel shines
      with this level after each start.
    '';
  };

  config = lib.mkIf cfg.enable {
    environment.systemPackages = [ light ];
    # The brightness of the last start must not come back before the limit.
    systemd.services."systemd-backlight@backlight:jingpad-oled".enable = false;

    systemd.services.jingpad-panel = lib.mkIf (cfg.panel.maxLevel > 0) {
      description = "Let the panel shine up to level ${toString cfg.panel.maxLevel}";
      wantedBy = [ "multi-user.target" ];
      after = [
        "sshd.service"
        "jingpad-usb.service"
      ];
      serviceConfig.Type = "oneshot";
      serviceConfig.RemainAfterExit = true;
      # The brightness too: with a dark panel nobody can find the control for it.
      script = "${lib.getExe light} rest";
      preStop = "echo 0 > /sys/module/panel_jingpad_lattice/parameters/max_level";
    };
    # The person at the tablet sets the brightness, below the limit.
    services.udev.extraRules = ''
      SUBSYSTEM=="backlight", ACTION=="add", RUN+="${pkgs.coreutils}/bin/chgrp video /sys/class/backlight/%k/brightness", RUN+="${pkgs.coreutils}/bin/chmod g+w /sys/class/backlight/%k/brightness"
    '';

    # The touch controller gets its power with the panel.
    systemd.services.jingpad-touch = {
      description = "Bind the touchscreen's driver each time the panel gets its power";
      wantedBy = [ "multi-user.target" ];
      path = [
        pkgs.gnugrep
        pkgs.util-linux
      ];
      serviceConfig = {
        Type = "exec";
        Restart = "on-failure";
        RestartSec = 10;
        RestartPreventExitStatus = 3;
      };
      script = builtins.readFile ../device/touch.sh;
    };
  };
}
