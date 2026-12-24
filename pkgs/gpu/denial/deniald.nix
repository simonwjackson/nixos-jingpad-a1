# Upstream's deniald with our two patches. Upstream's own Nix expression builds it. That takes
# most of an hour.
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
  (old: {
    pname = "deniald";
    patches = [
      ./two-scanout-buffers.patch
      ./draw-when-the-flip-returns-a-buffer.patch
    ];
    patchFlags = [ "-p2" ]; # upstream builds below source/compositor
    cargoBuildFlags = [
      "--features"
      "flutter"
      "--bin"
      "deniald"
    ];
    doCheck = false;
    postInstall = ''"$out/bin/deniald" --version'';
    # Upstream names x86_64 only, and ships packages for arm64 too.
    meta = old.meta // {
      platforms = [
        "aarch64-linux"
        "x86_64-linux"
      ];
    };
  })
