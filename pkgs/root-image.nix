# The ext4 image of one system, as small as it can be. The rescue on the tablet writes it
# into its file and enlarges it (../device/jingpad). `pkgs` is the package set of the
# build machine.
{
  pkgs,
  toplevel,
  # Why nobody may install this system, or null (./ssh-login.nix).
  refuse ? null,
}:
if refuse != null then
  pkgs.runCommand "jingpad-a1-root.img" { } ''
    echo ${pkgs.lib.escapeShellArg refuse}
    exit 1
  ''
else
  (pkgs.callPackage (pkgs.path + "/nixos/lib/make-ext4-fs.nix") {
    storePaths = [ toplevel ];
    volumeLabel = "JINGPAD_ROOT";
    populateImageCommands = ''
      mkdir -p files/nix/var/nix/profiles files/etc files/{dev,proc,sys}
      touch files/etc/NIXOS
      ln -s ${toplevel} files/nix/var/nix/profiles/system-1-link
      ln -s system-1-link files/nix/var/nix/profiles/system
    '';
  }).overrideAttrs
    (old: {
      name = "jingpad-a1-root.img";
      # ext4 keeps 5% for root, which is most of the free space of this small image.
      buildCommand = old.buildCommand + ''
        tune2fs -m 1 $img
        fsck.ext4 -n -f $img
      '';
    })
