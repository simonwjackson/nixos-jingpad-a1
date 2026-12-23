# The example evaluates with both kernels, with every option the other way, and with each
# variant of the kernel, down to the images. Building this check builds a text file.
{ pkgs, systems }:
let
  inherit (pkgs) lib;
  drvOf = package: builtins.unsafeDiscardStringContext package.drvPath;
in
pkgs.writeText "example-evaluates" (
  lib.concatStrings (
    lib.mapAttrsToList (
      name: system:
      let
        inherit (system.config.system) build;
      in
      ''
        ${name} system ${drvOf build.toplevel}
        ${name} root image ${drvOf build.jingpad-a1.rootImage}
        ${name} boot image ${drvOf build.jingpad-a1.bootImage}
        ${name} rescue ${drvOf build.jingpad-a1.rescue}
      ''
    ) systems
  )
)
