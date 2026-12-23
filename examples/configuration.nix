# A minimal NixOS for the JingPad A1: the device module, a user and your SSH key. Copy it
# into your own flake and change what is yours.
{ pkgs, ... }:
let
  # Put your public key here (cat ~/.ssh/id_ed25519.pub). The root image does not build
  # without one, because the screen is dark and SSH over the USB cable is the way in.
  sshKeys = [ ];
in
{
  nixpkgs.hostPlatform = "aarch64-linux";

  hardware.jingpad-a1 = {
    enable = true;
    # The tablet restarts by itself 30 minutes after each start. Turn this off when it
    # does what you want (docs/install.md).
    # trial.enable = false;
    # The screen stays dark until you raise this (docs/recovery.md, "The screen").
    # panel.maxLevel = 10;
  };

  networking.hostName = "jingpad";

  # Over the USB cable: ssh root@172.16.42.1
  users.users.root.openssh.authorizedKeys.keys = sshKeys;
  users.users.nixos = {
    isNormalUser = true;
    extraGroups = [
      "wheel"
      "video"
      "input"
      "networkmanager"
    ];
    openssh.authorizedKeys.keys = sshKeys;
    # For a login prompt on the screen. Change it.
    initialPassword = "nixos";
  };
  services.openssh.settings.PasswordAuthentication = false;

  # The tablet should not build its own system: build on a computer and copy it
  # (docs/install.md, "Updates").
  nix.settings.max-jobs = 0;

  environment.systemPackages = [ pkgs.vim ];

  system.stateVersion = "26.11";
}
