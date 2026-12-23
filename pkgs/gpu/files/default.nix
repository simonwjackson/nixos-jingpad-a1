# jingpad-gpu-files: the vendor's GPU libraries, from the tablet's own storage.
{
  lib,
  writeShellApplication,
  coreutils,
  e2fsprogs,
  unzip,
}:
writeShellApplication {
  name = "jingpad-gpu-files";
  runtimeInputs = [
    coreutils
    e2fsprogs
    unzip
  ];
  text = lib.replaceStrings [ "@hashes@" ] [ "${./android-files.sha256}" ] (
    builtins.readFile ./jingpad-gpu-files.sh
  );
  meta.description = "Take the vendor's GPU libraries out of the JingPad's stock system";
}
