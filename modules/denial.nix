# Denial as the session on the panel (../docs/graphics.md, "The session"): it starts with the
# tablet for one user, on tty1, on the PowerVR GPU.
{
  config,
  lib,
  pkgs,
  ...
}:
let
  parent = config.hardware.jingpad-a1;
  cfg = parent.denial;
  gpu = import ../pkgs/gpu { inherit pkgs; };
  format = pkgs.formats.json { };
  # In a login shell (ExecStart), so that Denial and the programs that it starts have the
  # environment that the user has everywhere else. jingpad-gpu-run is a program of the
  # system (gpu.nix).
  session = pkgs.writeShellScript "jingpad-denial-session" ''
    export PATH=${
      lib.makeBinPath [
        cfg.package
        # denial-session looks for it also when it does not start it.
        pkgs.xwayland
      ]
    }:$PATH
    # Programs draw with Mesa on the processor. The GPU's libraries do not listen to this.
    export LIBGL_ALWAYS_SOFTWARE=1
    # Every GPUI program (Denial's Settings) looks for a Vulkan GPU first and loads each of
    # Mesa's Vulkan drivers for it, some more than once. None of them is for this GPU.
    export VK_LOADER_DRIVERS_DISABLE='*'
    if systemctl is-active --quiet jingpad-gpu.service; then
      exec jingpad-gpu-run denial-session --no-xwayland
    fi
    echo "<4>the GPU did not start (systemctl status jingpad-gpu). Denial draws on the processor, slowly" >&2
    exec jingpad-gpu-run --software denial-session --no-xwayland --software-rendering
  '';
in
{
  options.hardware.jingpad-a1.denial = {
    enable = lib.mkEnableOption ''
      the compositor Denial as the session on the panel. It turns on `gpu.enable`, and it
      turns off every way into sleep'';

    user = lib.mkOption {
      type = lib.types.str;
      example = "alice";
      description = "Who is logged in on the panel, without a password, from the start of the tablet on.";
    };

    package = lib.mkOption {
      type = lib.types.package;
      default = gpu.denial;
      defaultText = lib.literalMD "Denial 0.7.7 with the two patches in `pkgs/gpu/denial`";
      description = ''
        Denial. A package of your own needs the two patches in `pkgs/gpu/denial` for its
        compositor: one for the display's small memory, one for the frame rate.
      '';
    };

    settings = lib.mkOption {
      inherit (format) type;
      default = { };
      example.power.idleDpmsTimeoutSeconds = 120;
      description = ''
        The defaults of Denial's settings, in the form of its settings.json. What the user
        changes in Denial's own Settings is in the home directory and wins. The values of
        this repository (`pkgs/gpu/denial/settings.json`) stay where you give no other one.
      '';
    };
  };

  config = lib.mkIf (parent.enable && cfg.enable) {
    hardware.jingpad-a1.gpu.enable = true;
    hardware.jingpad-a1.denial.settings = lib.mapAttrsRecursive (_: lib.mkDefault) (
      lib.importJSON ../pkgs/gpu/denial/settings.json
    );

    users.users.${cfg.user}.extraGroups = [
      "input"
      "video"
    ];

    systemd.services.jingpad-denial = {
      description = "Denial on the panel, for ${cfg.user}";
      wantedBy = [ "multi-user.target" ];
      wants = [
        "dbus.socket"
        "jingpad-gpu.service"
        "systemd-logind.service"
      ];
      after = [
        "dbus.socket"
        "getty@tty1.service"
        "jingpad-gpu.service"
        "systemd-logind.service"
        "systemd-user-sessions.service"
      ];
      conflicts = [ "getty@tty1.service" ];
      # A switch must not end what the user does.
      restartIfChanged = false;
      # A display that fails can work the next time. Not faster than once a minute then.
      startLimitIntervalSec = 0;
      environment = {
        XDG_SESSION_TYPE = "wayland";
        XDG_CURRENT_DESKTOP = "Denial";
        DENIAL_SHELL_PROFILE = "mobile";
        # The shell draws on the four fast processors (A75), the background work on the
        # slow ones (A55). Denial finds them itself when the kernel knows how fast each is
        # (boot.nix, deviceTreeNumbers), and that is new.
        DENIAL_BIG_CPUS = "4-7";
        DENIAL_LITTLE_CPUS = "0-3";
      };
      serviceConfig = {
        User = cfg.user;
        # The login makes the seat's session, which gives Denial the display and the inputs.
        PAMName = "login";
        TTYPath = "/dev/tty1";
        TTYReset = true;
        TTYVHangup = true;
        StandardInput = "tty-force";
        StandardOutput = "journal";
        StandardError = "journal";
        SyslogIdentifier = "jingpad-denial";
        UtmpIdentifier = "tty1";
        UtmpMode = "user";
        WorkingDirectory = "~";
        # For a try without a new system: lines NAME=VALUE, for example DENIAL_RUST_LOG=debug.
        EnvironmentFile = "-/var/lib/jingpad/denial.env";
        # The session counts only while its terminal is the one in front.
        ExecStartPre = "+${pkgs.kbd}/bin/chvt 1";
        ExecStart = "${pkgs.runtimeShell} --login ${session}";
        TimeoutStopSec = 20;
        Restart = "always";
        RestartSec = 2;
        RestartSteps = 5;
        RestartMaxDelaySec = 60;
      };
    };
    # No prompt there, not at the start and not after a switch. This is the name that
    # getty.target and logind ask for.
    systemd.services."autovt@tty1".enable = false;

    # Copies and not links (mode): Denial does not read a link, and it sees a new copy at once.
    environment.etc."xdg/denial/settings.json" = {
      source = format.generate "denial-settings.json" cfg.settings;
      mode = "0444";
    };
    environment.etc."denial/outputs.conf" = {
      source = lib.mkDefault ../pkgs/gpu/trial/outputs.conf;
      mode = lib.mkDefault "0444";
    };

    environment.systemPackages = [ cfg.package ];
    systemd.packages = [ cfg.package ];
    services.dbus.packages = [ cfg.package ];
    security.polkit.enable = true;
    xdg.portal = {
      enable = true;
      extraPortals = [
        cfg.package
        pkgs.xdg-desktop-portal-gtk
      ]
      # Screen sharing. Without PipeWire it ends at once, again and again.
      ++ lib.optional config.services.pipewire.enable pkgs.xdg-desktop-portal-wlr;
      # Which portal does what.
      configPackages = [ cfg.package ];
    };
    fonts.enableDefaultPackages = lib.mkDefault true;

    # Nobody has seen this tablet wake from sleep, and the power key does not end one. So
    # nothing may ask for it: not Denial (its settings), not the cover, not the key, not an
    # idle user. Denial turns the panel off and on with the power key.
    systemd.sleep.settings.Sleep = {
      AllowSuspend = "no";
      AllowHibernation = "no";
      AllowHybridSleep = "no";
      AllowSuspendThenHibernate = "no";
    };
    services.logind.settings.Login = {
      HandlePowerKey = "ignore";
      HandleSuspendKey = "ignore";
      HandleHibernateKey = "ignore";
      HandleLidSwitch = "ignore";
      HandleLidSwitchDocked = "ignore";
      HandleLidSwitchExternalPower = "ignore";
      IdleAction = "ignore";
    };
  };
}
