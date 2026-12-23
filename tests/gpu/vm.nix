# Denial on a display controller that only has dumb buffers, with the renderer
# on another device, as on the JingPad:
#
#               JingPad                        here
#   display     sprd (card0), no render node   vkms (card0), no render node
#   memory      sprd_gbm.so (gbm-dumb)         vkms_gbm.so (the same file)
#   renderer    pvr, PowerVR GLES              vgem, Mesa's llvmpipe
#
# So this shows that Denial takes its scanout buffers from our GBM backend,
# draws into them from the other device, and puts them on the display with
# modifiers and fences. It says nothing about the PowerVR driver or libhybris.
{
  pkgs,
  gbm-dumb ? pkgs.callPackage ../../pkgs/gpu/gbm-dumb { drivers = [ "vkms" ]; },
  denial ? pkgs.callPackage ./denial-release.nix { },
}:
let
  tools = pkgs.callPackage ./tools.nix { };
  # The test writes the mode to /run/denial-mode and restarts tty1.
  session = pkgs.writeShellScript "denial-test-session" ''
    mkdir -p ~/.config/denial
    touch ~/.config/denial/welcome # no first-run window over the home screen
    export XDG_SESSION_TYPE=wayland XDG_CURRENT_DESKTOP=Denial
    export DENIAL_SHELL_PROFILE=mobile DENIAL_NO_VULKAN=1 DENIAL_PLANES=off
    export DENIAL_RENDER_AUDIT=1 GBM_DUMB_LOG=1
    export DENIAL_DRM_DEVICE=/dev/dri/card0
    exec > /tmp/denial-session.log 2>&1 # deniald itself logs to the journal
    case $(cat /run/denial-mode) in
      split)
        export GBM_BACKENDS_PATH=${gbm-dumb}/lib/gbm:/run/opengl-driver/lib/gbm
        export DENIAL_RENDER_DEVICE=/dev/dri/renderD128 GBM_ALWAYS_SOFTWARE=1
        exec ${denial}/bin/denial-session --no-xwayland
        ;;
      software) # one device, Mesa's own GBM on it
        exec ${denial}/bin/denial-session --no-xwayland --software-rendering
        ;;
    esac
  '';
in
pkgs.testers.runNixOSTest {
  name = "denial-dumb-buffers";
  nodes.machine = {
    boot.kernelModules = [
      "vkms"
      "vgem"
    ];
    # The JingPad's panel: native portrait, 49.57 Hz.
    boot.kernelParams = [ "video=Virtual-1:1512x2072M@50" ];
    virtualisation = {
      cores = 4;
      memorySize = 3072;
      qemu.options = [ "-vga none" ];
    };
    hardware.graphics.enable = true;
    users.users.tablet = {
      isNormalUser = true;
      extraGroups = [
        "video"
        "render"
        "input"
        "kvm" # /dev/udmabuf, which llvmpipe needs for native fences
      ];
    };
    services.getty.autologinUser = "tablet";
    environment.loginShellInit = ''
      if [ "$(tty)" = /dev/tty1 ] && [ -e /run/denial-mode ]; then exec ${session}; fi
    '';
    environment.etc."denial/outputs.conf".text = ''
      Virtual-1=0,0
      scale=Virtual-1,2
      system_bar=hidden
      maximize_padding=0
    '';
    environment.systemPackages = [
      tools.gbm-contract
      tools.kms-shot
      pkgs.libdrm
      pkgs.netpbm
      pkgs.xwayland # denial-session wants to find it, also with --no-xwayland
    ];
    systemd.packages = [ denial ];
    services.dbus.packages = [ denial ];
    fonts.packages = [ pkgs.dejavu_fonts ];
  };
  testScript = ''
    def deniald_log():
        return machine.execute("cat /tmp/denial-session.log; journalctl -b --no-pager -o short-monotonic -t deniald -t denial-session")[1]

    def start(mode):
        machine.succeed(f"echo {mode} > /run/denial-mode; systemctl restart getty@tty1")

    def shoot(name):
        machine.succeed(f"kms-shot /dev/dri/card0 /tmp/{name}.ppm >&2; pnmtopng /tmp/{name}.ppm > /tmp/{name}.png")
        machine.copy_from_machine(f"/tmp/{name}.png")

    machine.wait_for_unit("multi-user.target")
    print(machine.succeed("ls -l /dev/dri /dev/udmabuf; head /sys/kernel/debug/dri/*/name; cat /sys/class/drm/*/modes | head -3"))

    with subtest("the GBM backend"):
        print(machine.succeed("GBM_BACKENDS_PATH=${gbm-dumb}/lib/gbm gbm-contract /dev/dri/card0 2>&1"))

    with subtest("Denial through the GBM backend"):
        start("split")
        try:
            machine.wait_until_succeeds("grep -q 'allocated by = deniald' /sys/kernel/debug/dri/0/framebuffer", timeout=120)
            machine.sleep(45)
            print(machine.succeed("cat /sys/kernel/debug/dri/0/state /sys/kernel/debug/dri/0/framebuffer"))
            print(machine.succeed("grep -h gbm /proc/$(pgrep -x deniald)/maps | awk '{print $6}' | sort -u"))
            shoot("home-split")
        finally:
            print(deniald_log())
  '';
}
