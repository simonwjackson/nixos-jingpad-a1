# jingpad-denial-trial in a virtual machine: sway on tty1, Denial in its place, and sway
# again after each way that this can end. The display is vkms with room for two buffers,
# and Denial has the vendor kernel's system calls (vm.nix says more about both).
{ pkgs, denial }:
let
  tools = pkgs.callPackage ./tools.nix { };
  gbm-dumb = pkgs.callPackage ../../pkgs/gpu/gbm-dumb { drivers = [ "vkms" ]; };
  # In place of jingpad-gpu-run.
  run = pkgs.writeShellScriptBin "vm-gpu-run" ''
    export DENIAL_DRM_DEVICE=/dev/dri/display DENIAL_RENDER_DEVICE=/dev/dri/renderer
    export GBM_BACKENDS_PATH=${gbm-dumb}/lib/gbm:/run/opengl-driver/lib/gbm GBM_ALWAYS_SOFTWARE=1
    export DENIAL_NO_VULKAN=1 DENIAL_PLANES=off
    export LD_PRELOAD=${tools.limit-dumb}/lib/limit-dumb.so LIMIT_DUMB_MIB=24
    case "$*" in
      *denial-session*) if [ -e /run/no-denial ]; then exec sleep 1000; fi ;;
      *gpu-path-check*) if [ -e /run/crash ]; then kill -SEGV $$; fi ;;
    esac
    exec ${tools.old-kernel}/bin/old-kernel "$@"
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
  nodes.machine = {
    boot.kernelModules = [
      "vkms"
      "vgem"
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
        lines = machine.succeed("cat /tmp/reset.log; rm /tmp/reset.log; rm /var/log/jingpad-denial-trial/last").splitlines()
        assert lines[0].startswith("bomb ") and lines[-1] == "defuse", lines

    machine.wait_for_unit("multi-user.target")
    machine.wait_until_succeeds("pgrep -x sway", timeout=60)

    with subtest("Denial runs until the time is over"):
        suspend = "busctl call org.freedesktop.login1 /org/freedesktop/login1 org.freedesktop.login1.Manager Suspend b false"
        trial("PASS Denial ran", "--for 40", f"! systemd-run --uid=tablet --pipe --wait {suspend} && systemd-inhibit --list | grep jingpad-denial-trial")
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
  '';
}
