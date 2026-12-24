# Tests of the graphics path (docs/graphics.md).
{ pkgs }:
let
  gpu = import ../../pkgs/gpu { inherit pkgs; };
in
{
  # These two need an arm64 machine and nothing else.
  vendor-egl = pkgs.callPackage ./android { inherit gpu; };
  run = pkgs.callPackage ./run.nix { inherit gpu; };

  # A program, for an arm64 machine with the vendor's libraries in a directory.
  vendor-libraries = pkgs.callPackage ./vendor-libraries.nix { inherit gpu; };

  # These need KVM. All but the first compile Denial's compositor.
  vm = import ./vm.nix { inherit pkgs; };
  vm-small-memory = import ./vm.nix {
    inherit pkgs;
    displayMiB = 64;
    inherit (gpu) denial;
  };
  vm-vendor-kernel = import ./vm.nix {
    inherit pkgs;
    displayMiB = 24;
    vendorKernel = true;
    inherit (gpu) denial;
  };
  pacing-vendor-kernel = import ./pacing.nix {
    inherit pkgs;
    inherit (gpu) denial;
    atLeast = 36; # 27 without draw-when-the-flip-returns-a-buffer.patch
  };
  pacing-mainline = import ./pacing.nix {
    inherit pkgs;
    inherit (gpu) denial;
    buffers = 3;
    vendorKernel = false;
  };
  shade = import ./shade.nix {
    inherit pkgs;
    inherit (gpu) denial;
  };
  session = import ./session.nix {
    inherit pkgs;
    inherit (gpu) denial;
  };
  trial = import ./trial.nix {
    inherit pkgs;
    inherit (gpu) denial;
  };
}
