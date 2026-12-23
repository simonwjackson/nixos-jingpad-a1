{
  description = "NixOS on the JingPad A1 (Unisoc UD710 / T7510)";

  inputs = {
    # The revision that Simon's fleet builds Denial with, so that the vendor GL
    # stack and the compositor share one glibc, libgbm and libglvnd.
    nixpkgs.url = "github:NixOS/nixpkgs/4975466d324710c576dc11ad614684e6bd8cad8e";
  };

  outputs =
    { nixpkgs, ... }:
    {
      packages.aarch64-linux = import ./pkgs/gpu { pkgs = nixpkgs.legacyPackages.aarch64-linux; };

      formatter.x86_64-linux = nixpkgs.legacyPackages.x86_64-linux.nixfmt;
    };
}
