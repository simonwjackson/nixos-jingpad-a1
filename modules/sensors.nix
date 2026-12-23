# The motion sensor and the picture that turns with the tablet.
#
# The sensors belong to a small processor that only Android's system can start. The driver
# takes over what a former kernel left running. So this works only after a kexec from the
# vendor's kernel, and it is off (../docs/hardware.md).
{
  config,
  lib,
  pkgs,
  ...
}:
let
  cfg = config.hardware.jingpad-a1;
  rotate = pkgs.writers.writePython3Bin "jingpad-rotate" {
    flakeIgnore = [
      "E501"
      "W503"
    ];
  } (builtins.readFile ../pkgs/rotate/jingpad-rotate.py);
in
{
  options.hardware.jingpad-a1.sensorHub = {
    enable = lib.mkEnableOption ''
      the accelerometer, light and proximity sensors. It needs a kexec from the vendor's
      kernel, which leaves the word jp.hub-token= on the command line. After a normal start
      of this tablet it does nothing'';
    rotateSwayOf = lib.mkOption {
      type = lib.types.nullOr lib.types.str;
      default = null;
      example = "alice";
      description = "Turn the picture and the touchscreen of this user's sway with the tablet.";
    };
  };

  config = lib.mkIf (cfg.enable && cfg.sensorHub.enable) {
    hardware.jingpad-a1.boot.deviceTreeStrings = [
      [
        "/pm-sbuf@dc00"
        "status"
        "okay"
      ]
      [
        "/soc/mailbox@320a0000"
        "status"
        "okay"
      ]
    ];
    systemd.services.jingpad-sensors = {
      description = "Take over the sensor hub from the kernel before";
      wantedBy = [ "multi-user.target" ];
      unitConfig.ConditionKernelCommandLine = "jp.hub-token";
      serviceConfig = {
        Type = "oneshot";
        RemainAfterExit = true;
        TimeoutStartSec = 20;
      };
      script = builtins.readFile ../device/sensors.sh;
    };
    systemd.services.jingpad-rotate = lib.mkIf (cfg.sensorHub.rotateSwayOf != null) {
      description = "Turn the picture with the tablet";
      wantedBy = [ "multi-user.target" ];
      requires = [ "jingpad-sensors.service" ];
      after = [ "jingpad-sensors.service" ];
      unitConfig.ConditionKernelCommandLine = "jp.hub-token";
      serviceConfig = {
        ExecStart = "${lib.getExe rotate} --user ${lib.escapeShellArg cfg.sensorHub.rotateSwayOf}";
        Restart = "on-failure";
        RestartSec = 5;
      };
    };
  };
}
