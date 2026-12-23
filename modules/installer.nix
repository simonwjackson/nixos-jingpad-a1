# What you build on the computer, in system.build.jingpad-a1 (../docs/install.md).
{
  config,
  lib,
  ...
}:
let
  cfg = config.hardware.jingpad-a1;
in
{
  config = lib.mkIf cfg.enable {
    hardware.jingpad-a1.build.rootImage = cfg.build.makeRootImage {
      inherit (config.system.build) toplevel;
      refuse = import ../pkgs/ssh-login.nix { inherit lib config; };
    };
  };
}
