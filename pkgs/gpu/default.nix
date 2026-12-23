# The JingPad's graphics path (docs/graphics.md): what lets a normal Linux
# compositor draw with the tablet's PowerVR GPU and show the result on its
# display controller.
{ pkgs }:
let
  inherit (pkgs) callPackage;
in
rec {
  gbm-dumb = callPackage ./gbm-dumb { };
  android-headers = callPackage ./libhybris/android-headers.nix { };
  libhybris = callPackage ./libhybris { inherit android-headers; };
  gbm-gralloc = callPackage ./gbm-gralloc { inherit libhybris android-headers; };
  ion-on-dma-heaps = callPackage ./ion { };
  path-check = callPackage ./path-check { };
}
