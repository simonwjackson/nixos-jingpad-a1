# What brings the tablet back when something hangs (../docs/boot-chain.md, "The time bomb
# and the watchdog"). The PMIC has one timer. The kernel command line starts it before the
# first driver, 120 seconds. systemd takes it over and feeds it. When the feeding ends,
# the PMIC resets the tablet, and the bootloader starts the partition "boot".
{
  config,
  lib,
  pkgs,
  ...
}:
let
  cfg = config.hardware.jingpad-a1;
  busybox = "${pkgs.pkgsStatic.busybox}/bin/busybox";
in
{
  options.hardware.jingpad-a1.trial = {
    enable = lib.mkOption {
      type = lib.types.bool;
      default = true;
      description = ''
        Restart the tablet by itself after `trial.minutes`, unless somebody stops
        jingpad-trial.service (`systemctl stop jingpad-trial`). For the first starts: when
        the screen stays dark and nobody can log in, Android comes back without help.
        Turn it off when the tablet does what you want.
      '';
    };
    minutes = lib.mkOption {
      type = lib.types.ints.between 5 1440;
      default = 30;
      description = "How long a trial runs.";
    };
  };

  config = lib.mkIf cfg.enable (
    lib.mkMerge [
      {
        systemd.settings.Manager = {
          WatchdogDevice = "/dev/watchdog0";
          RuntimeWatchdogSec = lib.mkDefault "60s";
          # A shutdown that hangs ends in a reset too.
          RebootWatchdogSec = lib.mkDefault "2min";
        };
        # The last words for the kernel log that survives the reset.
        systemd.shutdown.jingpad-mark = pkgs.writeShellScript "jingpad-mark" ''
          echo "jingpad: the root is read-only, the kernel restarts or powers off" > /dev/kmsg
        '';
      }
      (lib.mkIf cfg.trial.enable {
        # It must also end a start that hangs somewhere: no unit before it, nothing on the
        # disk after its first moment, and not even a shutdown stops it.
        systemd.services.jingpad-trial = {
          description = "Restart after ${toString cfg.trial.minutes} minutes, unless somebody stops this";
          wantedBy = [
            "sysinit.target"
            "emergency.target"
            "rescue.target"
          ];
          restartIfChanged = false;
          unitConfig = {
            DefaultDependencies = false;
            IgnoreOnIsolate = true;
            # systemd reads this one in [Unit] only.
            SurviveFinalKillSignal = true;
          };
          serviceConfig = {
            Type = "simple";
            ExecStart = "${busybox} sh ${../device/trial.sh} ${toString cfg.trial.minutes} ${busybox} ${config.systemd.package}/bin/systemctl";
            Restart = "on-failure";
            OOMScoreAdjust = -1000;
            # Not the journal: it may be what hangs.
            StandardOutput = "null";
            StandardError = "null";
          };
          path = lib.mkForce [ ];
        };
        users.motd = lib.mkDefault ''
          This is a trial: the tablet restarts ${toString cfg.trial.minutes} minutes after its start.
          To stay: systemctl stop jingpad-trial
        '';
      })
    ]
  );
}
