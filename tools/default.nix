# The programs that a person runs on a computer, with the tablet on the USB cable
# (../docs/install.md, ../docs/recovery.md). They write only the partitions recovery and
# boot, and the one file on userdata.
{
  pkgs,
  # Only the tests give another one.
  adb ? pkgs.android-tools,
}:
let
  inherit (pkgs) lib;
  python = pkgs.python3.withPackages (p: [ p.pyusb ]);
  source = lib.fileset.toSource {
    root = ./.;
    fileset = lib.fileset.fileFilter (file: !(file.hasExt "pyc")) ./jingpad;
  };
in
{
  jingpad = pkgs.writeShellApplication {
    name = "jingpad";
    runtimeInputs = [
      adb
      python
    ]
    ++ (with pkgs; [
      dtc
      e2fsprogs
      inetutils
    ]);
    runtimeEnv = {
      CHECK_IMAGE = "${../pkgs/boot-image/check.py}";
      PYTHONDONTWRITEBYTECODE = "1";
    };
    text = ''PYTHONPATH=${source} exec python3 -m jingpad "$@"'';
  };
  jingpad-firmware = import ./firmware.nix { inherit pkgs; };
}
