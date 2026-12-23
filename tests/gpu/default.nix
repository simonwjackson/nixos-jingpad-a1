# Tests of the graphics path (docs/graphics.md).
{ pkgs }:
{
  # Needs an arm64 machine and nothing else.
  vendor-egl = pkgs.callPackage ./android { gbmPackages = import ../../pkgs/gpu { inherit pkgs; }; };

  # Needs KVM.
  vm = import ./vm.nix { inherit pkgs; };
}
