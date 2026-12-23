# jingpad-firmware: takes the files of the stock system, on the tablet and on a computer
# (../docs/firmware.md).
{ pkgs }:
let
  inherit (pkgs) lib;
  source = lib.fileset.toSource {
    root = ./.;
    fileset = lib.fileset.unions [
      ./jingpad/__init__.py
      ./jingpad/firmware.py
      ./jingpad/images.py
      ./jingpad/wifi-board-layout.txt
    ];
  };
in
pkgs.writeShellApplication {
  name = "jingpad-firmware";
  runtimeInputs = with pkgs; [
    e2fsprogs
    python3
  ];
  text = ''
    PYTHONDONTWRITEBYTECODE=1 PYTHONPATH=${source} exec python3 -c 'from jingpad.firmware import main; main()' "$@"
  '';
}
