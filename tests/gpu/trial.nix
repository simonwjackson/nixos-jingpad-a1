# jingpad-denial-trial in a virtual machine: sway on tty1, Denial in its place, and sway
# again after each way that this can end. It has the traits of the tablet's vendor system
# that ended the first trials there:
#   - the display's memory holds three buffers for everybody, and the console has one
#   - only an authenticated client exports a buffer (vkms/ does both)
#   - systemd 262, where one "systemctl stop" is one transaction
#   - sound devices that nobody may open during a trial
# Denial has the vendor kernel's system calls (vm.nix says more).
{ pkgs, denial }:
let
  newer = builtins.fetchTree {
    type = "github";
    owner = "NixOS";
    repo = "nixpkgs";
    rev = "2786a2a72088ecf32aea5b3ec52099e6a7cff78f";
    narHash = "sha256-f/VVvxf5RsQgWVhUtefoca5ktVg0DA2bnkMOcmSnozo=";
  };
  systemd262 = (import newer { inherit (pkgs.stdenv.hostPlatform) system; }).systemd;
  tools = pkgs.callPackage ./tools.nix { };
  gbm-dumb = pkgs.callPackage ../../pkgs/gpu/gbm-dumb { drivers = [ "vkms" ]; };
  # In place of jingpad-gpu-run.
  run = pkgs.writeShellScriptBin "vm-gpu-run" ''
    export DENIAL_DRM_DEVICE=/dev/dri/display DENIAL_RENDER_DEVICE=/dev/dri/renderer
    export GBM_BACKENDS_PATH=${gbm-dumb}/lib/gbm:/run/opengl-driver/lib/gbm GBM_ALWAYS_SOFTWARE=1
    export DENIAL_NO_VULKAN=1 DENIAL_PLANES=off
    case "$*" in
      *denial-session*) if [ -e /run/no-denial ]; then exec sleep 1000; fi ;;
      *gpu-path-check*)
        # Somebody else is the display's master for as long as the check runs.
        until [ -e /run/master/has-it ]; do sleep 0.1; done
        ${tools.old-kernel}/bin/old-kernel "$@"
        status=$?
        touch /run/master/enough
        while [ -e /run/master/has-it ]; do sleep 0.1; done
        if [ -e /run/crash ]; then kill -SEGV $$; fi
        exit $status
        ;;
    esac
    exec ${tools.old-kernel}/bin/old-kernel "$@"
  '';
  # Becomes the display's master when the session on tty1 has ended, as a session that comes
  # back too early would, and gives it back.
  master = pkgs.writers.writePython3 "master" { } ''
    import fcntl
    import os
    import time

    SET_MASTER, DROP_MASTER = 0x641E, 0x641F
    card = os.open("/dev/dri/display", os.O_RDWR)
    try:
        fcntl.ioctl(card, DROP_MASTER, 0)  # the first one to open it is the master
    except OSError:
        pass
    while True:
        time.sleep(0.01)
        if os.path.exists("/run/master/wanted"):
            try:
                fcntl.ioctl(card, SET_MASTER, 0)
            except OSError:
                continue
            os.remove("/run/master/wanted")
            open("/run/master/has-it", "w").close()
            while not os.path.exists("/run/master/enough"):
                time.sleep(0.05)
            fcntl.ioctl(card, DROP_MASTER, 0)
            os.remove("/run/master/enough")
            os.remove("/run/master/has-it")
  '';
  # In place of a timer in the hardware.
  reset = pkgs.writeShellScript "reset" ''echo "$*" >> /tmp/reset.log'';
  trial = pkgs.callPackage ../../pkgs/gpu/trial {
    inherit denial run;
    path-check = pkgs.callPackage ../../pkgs/gpu/path-check { };
    outputs = pkgs.writeText "outputs.conf" ''
      Virtual-1=0,0
      mode=Virtual-1,1512,2072,50000
      scale=Virtual-1,2
      system_bar=hidden
    '';
  };
in
pkgs.testers.runNixOSTest {
  name = "denial-trial";
  nodes.machine =
    { config, ... }:
    {
      systemd.package = systemd262;
      boot.extraModulePackages = [ (config.boot.kernelPackages.callPackage ./vkms { }) ];
      boot.extraModprobeConfig = "options vkms region=${toString (3 * 12533760)} export_needs_auth=1 panel_mhz=49574 untimed_flips=1";
      boot.kernelModules = [
        "vkms"
        "vgem"
        "snd-dummy"
        "uinput"
      ];
      boot.kernelParams = [ "video=Virtual-1:1512x2072M@50" ];
      virtualisation = {
        cores = 4;
        memorySize = 3072;
        qemu.options = [ "-vga none" ];
      };
      services.udev.extraRules = ''
        SUBSYSTEM=="drm", KERNEL=="card*", DEVPATH=="*/vkms/drm/*", SYMLINK+="dri/display"
        SUBSYSTEM=="drm", KERNEL=="renderD*", DEVPATH=="*/vgem/drm/*", SYMLINK+="dri/renderer"
      '';
      hardware.graphics.enable = true;
      fonts.packages = [ pkgs.dejavu_fonts ];
      programs.sway.enable = true;
      users.users.tablet = {
        isNormalUser = true;
        extraGroups = [
          "video"
          "input"
          "kvm" # /dev/udmabuf
        ];
      };
      services.getty.autologinUser = "tablet";
      environment.loginShellInit = ''
        if [ "$(tty)" = /dev/tty1 ]; then
          WLR_RENDERER=pixman WLR_DRM_DEVICES=/dev/dri/display exec sway
        fi
      '';
      environment.systemPackages = [ trial ];
      # The lasting answer to the sound devices of the vendor's kernel (docs/graphics.md).
      services.udev.packages = [
        (pkgs.writeTextDir "lib/udev/rules.d/72-no-sound.rules" ''
          SUBSYSTEM=="sound", KERNEL=="pcm*", TAG-="uaccess", GROUP="root", MODE="0600"
        '')
      ];
      systemd.services.master = {
        wantedBy = [ "multi-user.target" ];
        serviceConfig = {
          ExecStart = master;
          RuntimeDirectory = "master";
          RuntimeDirectoryMode = "0777";
        };
      };
    };
  testScript = ''
    def sway_is_back():
        machine.wait_until_succeeds("pgrep -x sway", timeout=30)
        machine.succeed("grep -q 'allocated by = sway' /sys/kernel/debug/dri/vkms/framebuffer")
        machine.fail("pgrep -x deniald")
        machine.fail("systemd-inhibit --list | grep jingpad-denial-trial")
        assert machine.succeed("ls /run/systemd/user").strip() == ""

    def trial(result, options="", meanwhile=None):
        """Run one trial to its end and look at how it ended."""
        machine.succeed("touch /run/master/wanted")
        machine.succeed(f"TRIAL_RESET=${reset} jingpad-denial-trial start {options} > /tmp/start.log 2>&1 &")
        if meanwhile:
            machine.wait_until_succeeds("grep -q 'first frame' /var/log/jingpad-denial-trial/last/trial.log", timeout=90)
            machine.succeed(meanwhile)
        machine.wait_until_succeeds("test -e /var/log/jingpad-denial-trial/last/done", timeout=200)
        machine.sleep(3)
        print(machine.succeed("cat /tmp/start.log; ls -l /var/log/jingpad-denial-trial/last/"))
        end = machine.succeed("cat /var/log/jingpad-denial-trial/last/result").strip()
        assert end.startswith(result), f"{end}, and not {result}"
        sway_is_back()
        machine.succeed("test -e /dev/snd/controlC0")
        lines = machine.succeed("cat /tmp/reset.log; rm /tmp/reset.log; rm /var/log/jingpad-denial-trial/last").splitlines()
        assert lines[0].startswith("bomb ") and lines[-1] == "defuse", lines

    machine.wait_for_unit("multi-user.target")
    machine.wait_until_succeeds("pgrep -x sway", timeout=60)

    machine.succeed("systemctl --version | grep 'systemd 262'", "test -e /dev/snd/controlC0")

    with subtest("the user of the session opens the sound card and none of its streams"):
        user = "setpriv --reuid=tablet --regid=users --init-groups"
        machine.succeed(f"{user} test -r /dev/snd/controlC0", "test -c /dev/snd/pcmC0D0p")
        machine.fail(f"{user} test -r /dev/snd/pcmC0D0p", f"{user} test -r /dev/snd/pcmC0D0c")

    with subtest("Denial runs until the time is over"):
        suspend = "busctl call org.freedesktop.login1 /org/freedesktop/login1 org.freedesktop.login1.Manager Suspend b false"
        trial("PASS Denial ran", "--for 40 --swipe", f"! systemd-run --uid=tablet --pipe --wait {suspend} && systemd-inhibit --list | grep jingpad-denial-trial && find /dev/snd -ls && test -z \"$(find /dev/snd -type c)\"")
        machine.copy_from_machine("/var/log/jingpad-denial-trial", "logs")

    with subtest("Denial ends"):
        trial("FAIL Denial ended", meanwhile="pkill -KILL -x deniald")

    with subtest("Denial hangs"):
        trial("FAIL Denial hangs", meanwhile="pkill -STOP -x deniald")

    with subtest("no frame"):
        machine.succeed("touch /run/no-denial")
        trial("FAIL no frame", "--first-frame 10")
        machine.succeed("rm /run/no-denial")

    with subtest("the graphics path crashes before Denial"):
        machine.succeed("touch /run/crash")
        trial("FAIL gpu-path-check: a crash")
        machine.succeed("rm /run/crash")

    with subtest("somebody stops it"):
        trial("FAIL the trial was stopped", meanwhile="jingpad-denial-trial stop")

    with subtest("the script itself is killed"):
        trial("FAIL", meanwhile="systemctl kill --kill-whom=main -s KILL jingpad-denial-trial")

    with subtest("the kernel ends"):
        machine.succeed("touch /run/master/wanted")
        machine.succeed("TRIAL_RESET=${reset} jingpad-denial-trial start > /tmp/start.log 2>&1 &")
        machine.wait_until_succeeds("grep -q 'picture: ' /var/log/jingpad-denial-trial/last/trial.log", timeout=90)
        machine.sleep(3)
        machine.crash()
        machine.start()
        machine.wait_until_succeeds("pgrep -x sway", timeout=90)
        print(machine.succeed("ls -l /var/log/jingpad-denial-trial/last/"))
        machine.succeed(
            "cd /var/log/jingpad-denial-trial/last && grep -q 'gpu-path-check: PASS' trial.log && grep -q 'connected KMS output' denial-first.log",
            "test $(stat -c %s /var/log/jingpad-denial-trial/last/first.png) -gt 100000",
        )
  '';
}
