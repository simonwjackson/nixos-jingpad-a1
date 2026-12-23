# Tests of the graphics path (docs/graphics.md).
{ pkgs }:
let
  gpu = import ../../pkgs/gpu { inherit pkgs; };
in
{
  # Needs an arm64 machine and nothing else.
  vendor-egl = pkgs.callPackage ./android { inherit gpu; };

  # A program, for an arm64 machine with the vendor's libraries in a directory.
  vendor-libraries = pkgs.callPackage ./vendor-libraries.nix { inherit gpu; };

  # Needs KVM.
  vm = import ./vm.nix { inherit pkgs; };
}
