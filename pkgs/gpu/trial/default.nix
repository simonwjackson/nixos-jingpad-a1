# jingpad-denial-trial: Denial in place of the session on tty1, and back by itself.
{
  lib,
  writeShellApplication,
  writeShellScript,
  writeText,
  callPackage,
  coreutils,
  findutils,
  gawk,
  gnugrep,
  gnused,
  grim,
  kbd,
  procps,
  util-linux,
  xwayland,
  denial,
  path-check,
  run,
  outputs ? ./outputs.conf,
}:
let
  # As the user, on tty1.
  session = writeShellScript "denial-trial-session" ''
    # The system's fonts, icons and programs, as a login shell has them.
    path=$PATH
    if [ -r /etc/set-environment ]; then . /etc/set-environment; fi
    export PATH=$path:$PATH
    systemctl --user daemon-reload || true
    exec "$@"
  '';
in
writeShellApplication {
  name = "jingpad-denial-trial";
  # Not systemd: its programs must be the ones of the running system.
  runtimeInputs = [
    coreutils
    findutils
    gawk
    gnugrep
    gnused
    grim
    kbd
    path-check
    procps
    (callPackage ./swipe.nix { })
    util-linux
  ];
  text =
    lib.replaceStrings
      [
        "@denial@"
        "@wrapper@"
        "@settings@"
        "@settingsGlass@"
        "@outputs@"
        "@session@"
        "@path@"
      ]
      [
        "${denial}"
        "${lib.getExe run}"
        # The settings for this tablet, and no lock and no dark screen.
        "${writeText "settings.json" (
          builtins.toJSON (lib.importJSON ../denial/settings.json // lib.importJSON ./settings.json)
        )}"
        "${./settings.json}"
        "${outputs}"
        "${session}"
        # denial-session looks for Xwayland also when it does not start it.
        "${lib.makeBinPath [ xwayland ]}"
      ]
      (builtins.readFile ./jingpad-denial-trial.sh);
  meta.description = "Try Denial on the tablet and return to the present session";
}
