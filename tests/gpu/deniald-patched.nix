# Upstream's deniald with pkgs/gpu/denial's patch, for the virtual machine
# test. Upstream's own Nix expression builds it. Takes most of an hour.
{ callPackage }:
let
  # Not fetchFromGitHub: its Nix expression is imported below, and that would
  # need a build in the middle of the evaluation.
  src = builtins.fetchTree {
    type = "github";
    owner = "denialwm";
    repo = "denial";
    rev = "b6e73218cd08fccec245b500f27d2e156e3f0633"; # v0.7.7
    narHash = "sha256-2geDbNfPjP9VmBYxR30ANcE0Wqk9fx0Wq+7kRhmAHxk=";
  };
in
(callPackage "${src}/nix/compositor.nix" {
  inherit src;
  version = "0.7.7";
  buildIdentity = "0.7.7";
}).overrideAttrs
  {
    pname = "deniald";
    patches = [ ../../pkgs/gpu/denial/two-scanout-buffers.patch ];
    patchFlags = [ "-p2" ]; # upstream builds below source/compositor
    cargoBuildFlags = [
      "--features"
      "flutter"
      "--bin"
      "deniald"
    ];
    doCheck = false;
    postInstall = ''"$out/bin/deniald" --version'';
  }
