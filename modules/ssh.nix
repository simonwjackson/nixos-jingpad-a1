# SSH, the way in while the screen is dark. Your configuration brings the keys; the root
# image does not build without one (../pkgs/ssh-login.nix).
{ config, lib, ... }:
let
  cfg = config.hardware.jingpad-a1;
in
{
  config = lib.mkIf cfg.enable {
    services.openssh.enable = lib.mkDefault true;
    # One key, which the first start makes in a moment. An RSA key would hold up sshd.
    services.openssh.hostKeys = lib.mkDefault [
      {
        type = "ed25519";
        path = "/etc/ssh/ssh_host_ed25519_key";
      }
    ];
    # NetworkManager may take ten minutes to start, and network.target waits for
    # it. sshd listens on every address, so it needs neither.
    systemd.services.sshd =
      lib.mkIf (config.services.openssh.enable && !config.services.openssh.startWhenNeeded)
        {
          after = lib.mkForce [ "sshd-keygen.service" ];
        };
  };
}
