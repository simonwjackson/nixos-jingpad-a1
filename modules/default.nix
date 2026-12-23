# hardware.jingpad-a1: NixOS on the JingLing JingPad A1 (Unisoc UD710 / T7510).
#
# Each part is its own file. This one holds the options that they share.
# ../docs/scope.md lists all options.
{
  config,
  lib,
  pkgs,
  ...
}:
let
  cfg = config.hardware.jingpad-a1;
  parts = import ../pkgs { inherit pkgs; };
  set =
    if cfg.kernel.source == "mainline" then
      parts.mainline { inherit (cfg.kernel) variant; }
    else
      parts.perpetua;
in
{
  imports = [
    ./boot.nix
    ./watchdog.nix
    ./usb-gadget.nix
    ./ssh.nix
    ./firmware.nix
    ./panel.nix
    ./wireless.nix
    ./sensors.nix
    ./audio.nix
    ./installer.nix
  ]
  # Denial's and sway's way to the GPU (../docs/graphics.md).
  ++ lib.optional (lib.pathExists ./gpu.nix) ./gpu.nix;

  options.hardware.jingpad-a1 = {
    enable = lib.mkEnableOption "support for the JingLing JingPad A1";

    kernel = {
      source = lib.mkOption {
        type = lib.types.enum [
          "mainline"
          "perpetua"
        ];
        default = "mainline";
        description = ''
          The kernel. "mainline" is Linux 7.3.6 with the patches of this repository. Its
          drivers have run on the tablet (docs/hardware.md). "perpetua" is linux-perpetua
          with the same drivers (docs/perpetua.md).
        '';
      };
      variant = lib.mkOption {
        type = lib.types.nullOr (
          lib.types.enum [
            "audio"
            "ports"
            "sleep"
          ]
        );
        default = null;
        description = ''
          One more part for tests, only with `kernel.source = "mainline"`: "audio" is a
          sound card that needs a kexec from the vendor's kernel, "ports" is USB host mode
          and the microSD slot, "sleep" is the test levels of system sleep. Each ran on
          the tablet alone and never with another one (docs/kernel.md).
        '';
      };
      package = lib.mkOption {
        type = lib.types.package;
        readOnly = true;
        default = set.kernel;
        defaultText = lib.literalMD "the kernel that `kernel.source` and `kernel.variant` name";
        description = "The kernel of this system.";
      };
    };

    build = lib.mkOption {
      type = lib.types.lazyAttrsOf lib.types.raw;
      internal = true;
      description = "What the parts of this module build. system.build.jingpad-a1 shows it.";
    };
  };

  config = lib.mkIf cfg.enable {
    assertions = [
      {
        assertion = pkgs.stdenv.hostPlatform.system == "aarch64-linux";
        message = "hardware.jingpad-a1: the system must be aarch64-linux (nixpkgs.hostPlatform).";
      }
      {
        assertion = cfg.kernel.variant == null || cfg.kernel.source == "mainline";
        message = ''hardware.jingpad-a1: kernel.variant works only with kernel.source = "mainline".'';
      }
    ];
    hardware.jingpad-a1.build = {
      inherit (set)
        kernel
        modules
        initramfs
        makeBootImage
        baseParams
        rescue
        ;
      inherit (parts) extents makeRootImage;
    };
    system.build.jingpad-a1 = cfg.build;
  };
}
