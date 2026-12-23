# Tests of the graphics path (docs/graphics.md). `vm` needs KVM.
{ pkgs }:
{
  vm = import ./vm.nix { inherit pkgs; };
}
