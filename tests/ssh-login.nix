# pkgs/ssh-login.nix must find each system that nobody can log in to. The cases
# are the example system with one change, evaluated by NixOS itself. And the root image
# of the example, which has no key, must say so.
{ pkgs, example }:
let
  inherit (pkgs) lib;
  key = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOyGfctdMzbMiTmiu23aGGdE7bfKZlo2SFzUFU8SnCmj test";
  root.users.users.root.openssh.authorizedKeys.keys = [ key ];
  user.users.users.nixos.openssh.authorizedKeys.keys = [ key ];
  sshd = settings: { services.openssh.settings = settings; };
  nobody = "no user that may log in has a key";
  cases = {
    # name = [ modules, part of the reason or null ]
    "no key" = [
      [ ]
      nobody
    ];
    "a key for root" = [
      [ root ]
      null
    ];
    "a key for a user" = [
      [ user ]
      null
    ];
    "a key from a file" = [
      [ { users.users.root.openssh.authorizedKeys.keyFiles = [ (pkgs.writeText "key" key) ]; } ]
      null
    ];
    "SSH is off" = [
      [
        root
        { services.openssh.enable = false; }
      ]
      "services.openssh.enable is false"
    ];
    "keys are off" = [
      [
        root
        (sshd { PubkeyAuthentication = false; })
      ]
      "PubkeyAuthentication is off"
    ];
    "root may not log in" = [
      [
        root
        (sshd { PermitRootLogin = "no"; })
      ]
      nobody
    ];
    "root may not log in, but a user may" = [
      [
        root
        user
        (sshd { PermitRootLogin = "no"; })
      ]
      null
    ];
    "a key only for a user without a shell" = [
      [ { users.users.sshd.openssh.authorizedKeys.keys = [ key ]; } ]
      nobody
    ];
    "only other users are allowed" = [
      [
        user
        (sshd { AllowUsers = [ "somebody" ]; })
      ]
      nobody
    ];
    "the user is allowed from one network" = [
      [
        user
        (sshd { AllowUsers = [ "nixos@172.16.42.*" ]; })
      ]
      null
    ];
    "the group of the user is denied" = [
      [
        user
        (sshd { DenyGroups = [ "wheel" ]; })
      ]
      nobody
    ];
  };
  problem =
    name:
    let
      modules = lib.elemAt cases.${name} 0;
      expected = lib.elemAt cases.${name} 1;
      reason = import ../pkgs/ssh-login.nix {
        inherit lib;
        inherit (example.extendModules { inherit modules; }) config;
      };
      ok = if expected == null then reason == null else reason != null && lib.hasInfix expected reason;
    in
    lib.optional (!ok) "${name}: expected ${toString expected}, got: ${toString reason}";
  problems = lib.concatMap problem (lib.attrNames cases);
in
if problems != [ ] then
  throw "ssh-login:\n  ${lib.concatStringsSep "\n  " problems}"
else
  pkgs.runCommand "check-ssh-login" { } ''
    grep -F ${lib.escapeShellArg nobody} \
      ${pkgs.testers.testBuildFailure example.config.system.build.jingpad-a1.rootImage}/testBuildFailure.log
    echo ${toString (lib.length (lib.attrNames cases))} cases > $out
  ''
