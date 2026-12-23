# The PowerVR GPU (../docs/graphics.md): the vendor's libraries where they look for each
# other, the kernel driver, access for the desktop user, and jingpad-gpu-run, which
# gives a compositor its environment. It does not choose a compositor.
{
  config,
  lib,
  pkgs,
  ...
}:
let
  parent = config.hardware.jingpad-a1;
  cfg = parent.gpu;
  gpu = import ../pkgs/gpu { inherit pkgs; };
in
{
  options.hardware.jingpad-a1.gpu = {
    enable = lib.mkEnableOption "the PowerVR GPU with the vendor's libraries";

    androidFiles = lib.mkOption {
      type = lib.types.externalPath;
      default = "/var/lib/jingpad/android";
      description = ''
        Directory on the tablet for the vendor's GPU libraries (22 MB). They are not
        ours to publish. The first start takes them out of the tablet's own partition
        "super", which stays as it is. When that partition is empty, put them here
        yourself: `jingpad-gpu-files` takes them from an image too.
      '';
    };
  };

  config = lib.mkIf (parent.enable && cfg.enable) {
    environment.systemPackages = [
      gpu.files
      gpu.path-check
      gpu.run
    ];

    boot.extraModulePackages = [ parent.build.modules.pvrsrvkm ];
    # The device tree names it, so udev would load it before its firmware is there.
    boot.blacklistedKernelModules = [ "pvrsrvkm" ];
    # 384 MHz at 0.70 V, the lowest step and the one with the most hours on the tablet.
    # The driver allows no higher one without dvfs_max_index.
    boot.extraModprobeConfig = "options pvrsrvkm dvfs_governor=userspace";

    systemd.services.jingpad-gpu = {
      description = "The PowerVR GPU: libraries, kernel driver and firmware";
      wantedBy = [ "multi-user.target" ];
      wants = [ "jingpad-firmware.service" ];
      before = [
        "display-manager.service"
        "getty@tty1.service"
      ];
      after = [
        "systemd-tmpfiles-setup.service"
        "jingpad-firmware.service"
      ];
      path = [
        gpu.files
        pkgs.coreutils
        pkgs.gnugrep
        pkgs.kmod
      ];
      environment = {
        ANDROID_FILES = cfg.androidFiles;
        ANDROID_CONFIG = gpu.android-config;
      };
      serviceConfig = {
        Type = "oneshot";
        RemainAfterExit = true;
        TimeoutStartSec = 180;
      };
      script = builtins.readFile ./gpu.sh;
    };

    # The GPU driver's fences, and the memory that the vendor's gralloc (dma_heap, or
    # ion on the vendor's kernel) and Mesa's software renderer (udmabuf) ask for.
    services.udev.extraRules = ''
      KERNEL=="pvr_sync", GROUP="video", MODE="0660"
      KERNEL=="ion", GROUP="video", MODE="0660"
      KERNEL=="udmabuf", GROUP="video", MODE="0660"
      SUBSYSTEM=="dma_heap", GROUP="video", MODE="0660"
    '';

    # Programs draw with Mesa on the processor (../docs/graphics.md, "Programs").
    hardware.graphics.enable = true;
  };
}
