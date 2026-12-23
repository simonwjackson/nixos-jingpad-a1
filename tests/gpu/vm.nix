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
    export DENIAL_DRM_DEVICE=/dev/dri/display
    exec > /tmp/denial-session.log 2>&1 # deniald itself logs to the journal
    case $(cat /run/denial-mode) in
      split)
        export GBM_BACKENDS_PATH=${gbm-dumb}/lib/gbm:/run/opengl-driver/lib/gbm
        export DENIAL_RENDER_DEVICE=/dev/dri/renderer GBM_ALWAYS_SOFTWARE=1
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
    # Either card can be the first one.
    services.udev.extraRules = ''
      SUBSYSTEM=="drm", KERNEL=="card*", DEVPATH=="*/vkms/drm/*", SYMLINK+="dri/display"
      SUBSYSTEM=="drm", KERNEL=="renderD*", DEVPATH=="*/vgem/drm/*", SYMLINK+="dri/renderer"
    '';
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
      mode=Virtual-1,1512,2072,50000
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
    import re

    def keep(name, command):
        machine.succeed(f"{command} > /tmp/{name} 2>&1")
        machine.copy_from_machine(f"/tmp/{name}")

    def denial(mode):
        """Start Denial, wait for its home screen, keep the evidence."""
        machine.succeed(f"echo {mode} > /run/denial-mode; systemctl restart getty@tty1")
        try:
            machine.wait_until_succeeds("grep -q 'allocated by = deniald' /sys/kernel/debug/dri/vkms/framebuffer", timeout=120)
            # The shell fades in. After 30 s without input it locks the screen.
            machine.sleep(15)
            keep(f"{mode}-kms-state.txt", "cat /sys/kernel/debug/dri/vkms/state /sys/kernel/debug/dri/vkms/framebuffer")
            keep(f"{mode}-maps.txt", "grep -h -e gbm -e gallium -e EGL /proc/$(pgrep -x deniald)/maps | awk '{print $6}' | sort -u")
            print(machine.succeed(f"cat /tmp/{mode}-maps.txt; kms-shot /dev/dri/display /tmp/{mode}.ppm; pnmtopng /tmp/{mode}.ppm > /tmp/{mode}.png"))
            machine.copy_from_machine(f"/tmp/{mode}.png")
        finally:
            keep(f"{mode}-deniald.log", "journalctl -b --no-pager -o cat -t deniald --since \"$(systemctl show -P ActiveEnterTimestamp getty@tty1 | cut -d' ' -f2,3)\"")
            print(machine.execute(f"cat /tmp/denial-session.log; grep -v -e audit -e IMPORTANT /tmp/{mode}-deniald.log")[1])
        return machine.succeed(f"cat /tmp/{mode}-deniald.log")

    machine.wait_for_unit("multi-user.target")
    print(machine.succeed("ls -l /dev/dri /dev/udmabuf"))

    with subtest("the GBM backend"):
        print(machine.succeed("GBM_BACKENDS_PATH=${gbm-dumb}/lib/gbm gbm-contract /dev/dri/display 2>&1"))

    with subtest("Denial through the GBM backend"):
        log = denial("split")
        assert len(re.findall("gbm-dumb: 1512x2072 XR24", log)) == 3, "three scanout buffers from gbm-dumb"
        assert "scene imported output-local scanout directly" in log
  '';
}
