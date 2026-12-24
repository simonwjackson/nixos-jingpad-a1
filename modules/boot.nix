# The kernel, the root filesystem and the boot image (../docs/boot-chain.md).
{
  config,
  lib,
  pkgs,
  ...
}:
let
  cfg = config.hardware.jingpad-a1;
  inherit (cfg) build;
  image =
    partition:
    build.makeBootImage {
      inherit partition;
      inherit (config.boot) kernelParams;
      inherit (cfg.boot) deviceTreeStrings deviceTreeNumbers;
    };
  writeBootImage = pkgs.writeShellApplication {
    name = "jingpad-write-boot-image";
    runtimeInputs = with pkgs; [
      coreutils
      diffutils
      util-linux
    ];
    text = builtins.readFile ../device/write-boot-image.sh;
  };
  # What must run before a start counts.
  needed =
    lib.optional config.services.openssh.enable (
      if config.services.openssh.startWhenNeeded then "sshd.socket" else "sshd.service"
    )
    ++ lib.optional cfg.trial.enable "jingpad-trial.service";
in
{
  options.hardware.jingpad-a1.boot = {
    partition = lib.mkOption {
      type = lib.types.enum [
        "recovery"
        "boot"
      ];
      default = "recovery";
      description = ''
        The partition that this system starts from. Start with "recovery": then a normal
        start is still Android, which is the way back when something fails. With "boot"
        every start is NixOS and Android does not start any more. Nothing writes a
        partition by itself: `jingpad-write-boot-image` does, when you call it.
      '';
    };
    deviceTreeStrings = lib.mkOption {
      type = lib.types.listOf (lib.types.listOf lib.types.str);
      default = [ ];
      internal = true;
      description = "Texts to set in the device tree of the image: [ path property text ].";
    };
    deviceTreeNumbers = lib.mkOption {
      type = lib.types.listOf (lib.types.listOf lib.types.str);
      # How fast each processor is, in the vendor's numbers: four A55 and four A75. Without
      # them Linux takes all eight for equal, and a program that needs a whole processor can
      # stay on a slow one, which needs 3.3 times as long (measured). Here and not in the
      # kernel's own files, so that the kernel stays the one that ran on the tablet. Move it
      # there with the next kernel.
      default = lib.concatLists (
        lib.genList (n: [
          [
            "/cpus/cpu@${if n == 0 then "0" else "${toString n}00"}"
            "capacity-dmips-mhz"
            "544"
          ]
          [
            "/cpus/cpu@${toString (n + 4)}00"
            "capacity-dmips-mhz"
            "1024"
          ]
        ]) 4
      );
      internal = true;
      description = "Numbers to set in the device tree of the image: [ path property number ].";
    };
  };

  config = lib.mkIf cfg.enable {
    boot.kernelPackages = pkgs.linuxPackagesFor cfg.kernel.package;
    # The kernel is cross-built on x86_64, and NixOS takes the file name from there.
    system.boot.loader.kernelFile = lib.mkForce "Image";
    boot.kernelParams = lib.mkBefore build.baseParams;
    boot.consoleLogLevel = lib.mkDefault 7;
    # The boot image has its own ramdisk, and the bootloader reads its own device tree.
    boot.initrd.enable = false;
    hardware.deviceTree.enable = lib.mkDefault false;

    boot.loader.grub.enable = false;
    boot.loader.systemd-boot.enable = false;
    boot.loader.external = {
      enable = true;
      # A switch does not write a partition of the tablet. It says when one is needed.
      installHook = pkgs.writeShellScript "jingpad-boot-hint" ''
        image=$(${pkgs.coreutils}/bin/readlink -f "$1/jingpad-boot-image")
        ${lib.getExe writeBootImage} --compare "$image" ${cfg.boot.partition} || true
      '';
    };
    system.systemBuilderCommands = "ln -s ${image cfg.boot.partition} $out/jingpad-boot-image";
    environment.systemPackages = [
      writeBootImage
      build.extents
    ];
    hardware.jingpad-a1.build = {
      # The image for boot.partition.
      bootImage = image cfg.boot.partition;
      inherit writeBootImage;
    };

    # The ramdisk mounts it: a file on Android's userdata, through the device mapper
    # (../docs/storage.md). NixOS only mounts it again with these options.
    fileSystems."/" = {
      device = "/dev/root";
      fsType = "ext4";
      options = [ "nodiscard" ];
      # The ramdisk has checked it already.
      noCheck = true;
    };

    # The ramdisk leaves a mark and a guard (../device/functions, arm_start_guard). When SSH
    # answers, this takes both away. With the mark still there the next start stays in the
    # rescue, and the guard restarts the tablet after ten minutes.
    systemd.services.jingpad-started = {
      description = "Tell the ramdisk that this start reached SSH";
      wantedBy = [ "multi-user.target" ];
      after = [
        "sshd.service"
        "jingpad-usb.service"
        "jingpad-trial.service"
      ];
      unitConfig.ConditionPathExists = "/var/lib/jingpad/start-attempt";
      serviceConfig.Type = "oneshot";
      path = [
        config.systemd.package
        pkgs.procps
      ];
      script = ''
        ${lib.concatMapStrings (unit: ''
          systemctl is-active --quiet ${unit} || { echo "<3>${unit} does not run" >&2; exit 1; }
        '') needed}
        rm /var/lib/jingpad/start-attempt
        sync
        pkill -f jingpad-start-guard || echo "there was no start guard"
      '';
    };

    # The first start tells Nix which store paths the image has.
    systemd.services.jingpad-register = {
      wantedBy = [ "sysinit.target" ];
      before = [
        "sysinit.target"
        "nix-daemon.service"
      ];
      after = [ "local-fs.target" ];
      unitConfig = {
        ConditionPathExists = "/nix-path-registration";
        DefaultDependencies = false;
      };
      serviceConfig = {
        Type = "oneshot";
        TimeoutStartSec = 300;
      };
      script = ''
        ${config.nix.package}/bin/nix-store --load-db < /nix-path-registration
        rm /nix-path-registration
      '';
    };

    # Emergency mode is a prompt on a dark screen without a network. Go on.
    systemd.enableEmergencyMode = lib.mkDefault false;
    # After a reset the last seconds of the journal are what counts.
    services.journald.settings.Journal = {
      SyncIntervalSec = lib.mkDefault "10s";
      SystemMaxUse = lib.mkDefault "500M";
    };
  };
}
