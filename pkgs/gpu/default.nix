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
  files = callPackage ./files { };
  deniald = callPackage ./denial/deniald.nix { };
  denial = callPackage ./denial { inherit deniald; };
  # Two small text files where the vendor's libraries look for them:
  # /system/build.prop and /vendor/etc/powervr.ini.
  android-config = pkgs.runCommand "jingpad-android-config" { } ''
    install -Dm444 -t $out ${./run/build.prop} ${./run/powervr.ini}
    mv $out/*build.prop $out/build.prop
    mv $out/*powervr.ini $out/powervr.ini
  '';
  run = callPackage ./run {
    inherit
      gbm-dumb
      gbm-gralloc
      libhybris
      ion-on-dma-heaps
      ;
  };
  trial = callPackage ./trial { inherit denial path-check run; };
}
