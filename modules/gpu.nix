# The PowerVR GPU (docs/graphics.md): the vendor's libraries where they look
# for each other, the kernel driver, access for the desktop user, and
# jingpad-gpu-run, which gives a compositor its environment. It does not
# choose a compositor.
{
  config,
  lib,
  pkgs,
  ...
}:
let
  cfg = config.hardware.jingpad-a1.gpu;
  gpu = import ../pkgs/gpu { inherit pkgs; };
in
{
  options.hardware.jingpad-a1.gpu = {
    enable = lib.mkEnableOption "the PowerVR GPU with the vendor's libraries";

    androidFiles = lib.mkOption {
      type = lib.types.externalPath;
      default = "/var/lib/jingpad-a1/android";
      description = ''
        Directory on the tablet with the vendor's GPU libraries, as
        `system/lib64` and `vendor/lib64`. `pkgs/gpu/android-files.sha256`
        lists the files. They are not ours to publish: take them from your own
        tablet or from the official ROM.
      '';
    };

    checkFiles = lib.mkOption {
      type = lib.types.bool;
      default = true;
      description = ''
        Compare the libraries with the known hashes before the driver starts.
        The libraries and the kernel driver must be one build of the DDK
        (1.11@5516664).
      '';
    };
  };

  config = lib.mkIf cfg.enable {
    environment.systemPackages = [
      gpu.run
      gpu.path-check
    ];

    # Android libraries have absolute paths in them.
    systemd.tmpfiles.settings."10-jingpad-gpu" = {
      "/system/lib64"."L+".argument = "${cfg.androidFiles}/system/lib64";
      "/system/build.prop"."L+".argument = "${gpu.android-config}/build.prop";
      "/vendor/lib64"."L+".argument = "${cfg.androidFiles}/vendor/lib64";
      "/vendor/etc/powervr.ini"."L+".argument = "${gpu.android-config}/powervr.ini";
    };

    # 384 MHz and 0.70 V, the lowest step. The driver allows no other one
    # unless it is told to (dvfs_max_index), and "userspace" does not ask.
    boot.extraModprobeConfig = "options pvrsrvkm dvfs_governor=userspace";

    systemd.services.jingpad-gpu = {
      description = "JingPad PowerVR GPU: kernel driver and firmware";
      wantedBy = [ "multi-user.target" ];
      before = [
        "display-manager.service"
        "getty@tty1.service"
      ];
      after = [ "systemd-tmpfiles-setup.service" ];
      path = [
        pkgs.coreutils
        pkgs.gnugrep
        pkgs.kmod
      ];
      serviceConfig = {
        Type = "oneshot";
        RemainAfterExit = true;
        TimeoutStartSec = 60;
      };
      script = ''
        ${lib.optionalString cfg.checkFiles ''
          cd ${lib.escapeShellArg cfg.androidFiles}
          sha256sum --check --quiet ${../pkgs/gpu/android-files.sha256}
        ''}
        ${builtins.readFile ./gpu-start.sh}
      '';
    };

    services.udev.extraRules = ''
      # The GPU driver's fences, and the memory that the vendor's gralloc and
      # Mesa's software renderer ask for.
      KERNEL=="pvr_sync", GROUP="video", MODE="0660"
      KERNEL=="ion", GROUP="video", MODE="0660"
      KERNEL=="udmabuf", GROUP="video", MODE="0660"
      SUBSYSTEM=="dma_heap", GROUP="video", MODE="0660"
    '';

    # Programs draw with Mesa on the processor (docs/graphics.md, "Programs").
    hardware.graphics.enable = true;
  };
}
