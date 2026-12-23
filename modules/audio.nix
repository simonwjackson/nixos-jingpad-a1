# The sound card, for tests, with kernel.variant = "audio" (../pkgs/modules/jingpad-audio).
{
  config,
  lib,
  pkgs,
  ...
}:
let
  cfg = config.hardware.jingpad-a1;
in
{
  config = lib.mkIf (cfg.enable && cfg.kernel.variant == "audio") {
    boot.extraModulePackages = [ cfg.build.modules.jingpad-audio ];
    boot.blacklistedKernelModules = [ "jingpad_audio" ];
    # The card takes one stream at a time, and each one starts a scene in the DSP. A sound
    # server would keep it busy.
    services.pipewire.enable = lib.mkForce false;
    systemd.services.jingpad-audio = {
      description = "Start the audio DSP and the sound card";
      wantedBy = [ "multi-user.target" ];
      requires = [ "jingpad-firmware.service" ];
      after = [ "jingpad-firmware.service" ];
      # The start of the DSP wants the power domains as the kernel before left them.
      before = [ "jingpad-wireless.service" ];
      serviceConfig = {
        Type = "oneshot";
        RemainAfterExit = true;
        TimeoutStartSec = 30;
      };
      restartIfChanged = false;
      path = [ pkgs.kmod ];
      script = ''
        amplifiers_off() {
          [ "$(cat /sys/bus/i2c/drivers/jingpad-aw87519/*/state | grep -cx 'reset line low')" = 2 ]
        }
        amplifiers_off || { echo "<3>the speaker amplifiers are not both in reset" >&2; exit 1; }
        modprobe jingpad_audio
        amplifiers_off || { echo "<3>an amplifier left its reset" >&2; exit 1; }
        cat /sys/bus/platform/drivers/roc1-daily-audio/daily-audio/state
        grep '\[JingPadDaily' /proc/asound/cards
      '';
    };
  };
}
