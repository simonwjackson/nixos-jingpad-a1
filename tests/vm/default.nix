# The finished boot images in QEMU, with the real kernel, ramdisk and NixOS (run.py).
# Without KVM, so on any computer: it takes about 50 minutes.
{
  pkgs,
  tabletPkgs,
  parts,
  tools,
  example,
  # The images and the drivers under test.
  mainline ? parts.mainline { },
  modules ? import ./modules.nix {
    inherit pkgs;
    inherit (mainline) kernel;
  },
  # Units that may fail, because QEMU does not have their hardware.
  mayFail ? [
    "jingpad-touch.service"
    "jingpad-wireless.service"
  ],
}:
let
  inherit (pkgs) lib;
  # Made for this test and never written down.
  key = pkgs.runCommand "jingpad-a1-test-key" { nativeBuildInputs = [ pkgs.openssh ]; } ''
    mkdir $out
    ssh-keygen -q -t ed25519 -N "" -C test -f $out/id
  '';
  system = example.extendModules {
    modules = [
      {
        # Not authorizedKeys.keyFiles, because that reads the file during the evaluation.
        environment.etc."ssh/authorized_keys.d/root" = {
          source = "${key}/id.pub";
          mode = "0444";
        };
        environment.systemPackages = [ tabletPkgs.iw ];
        # The computer's end of the cable is in the same kernel.
        networking.networkmanager.unmanaged = [ "interface-name:vm*" ];
        # QEMU has no such timer.
        systemd.settings.Manager.WatchdogDevice = lib.mkForce "/dev/null";
      }
    ];
  };
  build = system.config.system.build.jingpad-a1;
  root = parts.makeRootImage { inherit (system.config.system.build) toplevel; };
  # What Android 10 has: make_f2fs is f2fs-tools 1.13, with -g android.
  f2fsAndroid = pkgs.f2fs-tools.overrideAttrs (old: {
    version = "1.13.0";
    src = pkgs.fetchgit {
      url = "https://git.kernel.org/pub/scm/linux/kernel/git/jaegeuk/f2fs-tools.git";
      tag = "v1.13.0";
      hash = "sha256-8hzirceBrtfX7IcTBcA+qNuSjXl0danEENq8rZmN3EA=";
    };
    patches = [ ];
    buildInputs = with pkgs; [
      libselinux
      util-linux
    ];
    env = (old.env or { }) // {
      NIX_CFLAGS_COMPILE = "-std=gnu11 -Wno-error";
    };
  });
in
pkgs.runCommand "check-virtual-tablet"
  {
    nativeBuildInputs = with pkgs; [
      android-tools
      cpio
      dtc
      e2fsprogs
      openssh
      python3
      qemu
      tools.jingpad
    ];
    passthru = {
      inherit
        system
        root
        modules
        f2fsAndroid
        ;
    };
    requiredSystemFeatures = [ "big-parallel" ];
  }
  ''
    install -m600 ${key}/id id
    # A loaded computer needs hours: 41 minutes to write the root, and more than 20 to read
    # the store back.
    timeout ${toString (8 * 3600)} python3 ${./run.py} --rescue ${mainline.rescue} --image ${build.bootImage} --root ${root} \
      --key id --modules ${modules}/in-order --busybox ${tabletPkgs.pkgsStatic.busybox}/bin/busybox \
      --vm-init ${./vm-init} --f2fs-android ${f2fsAndroid}/bin --f2fs ${pkgs.f2fs-tools}/bin \
      --may-fail ${lib.escapeShellArg (lib.concatStringsSep " " mayFail)}
    mkdir $out
    cp *.log $out/
  ''
