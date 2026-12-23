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
  denial ? pkgs.callPackage ../../pkgs/gpu/denial { },
  # Give the display this much memory, as the JingPad's 64 MiB, and look at
  # what happens when Denial builds its buffers anew. null: no limit.
  displayMiB ? null,
  # Only the system calls of the vendor's 4.14 kernel. There the console has one of the
  # three buffers that fit, so displayMiB = 24 goes with it: two buffers.
  vendorKernel ? false,
}:
let
  inherit (pkgs) lib;
  tools = pkgs.callPackage ./tools.nix { };
  path-check = pkgs.callPackage ../../pkgs/gpu/path-check { };
  # The test writes the mode (split or software) to /run/denial-mode and restarts tty1.
  session = pkgs.writeShellScript "denial-test-session" ''
    mkdir -p ~/.config/denial
    touch ~/.config/denial/welcome # no first-run window over the home screen
    # Without a lock and a dark screen after 30 s.
    install -m644 ${../../pkgs/gpu/trial/settings.json} ~/.config/denial/settings.json
    export XDG_SESSION_TYPE=wayland XDG_CURRENT_DESKTOP=Denial
    export DENIAL_SHELL_PROFILE=mobile DENIAL_NO_VULKAN=1 DENIAL_PLANES=off
    export DENIAL_RENDER_AUDIT=1 GBM_DUMB_LOG=1
    export DENIAL_DRM_DEVICE=/dev/dri/display
    exec > /tmp/denial-session.log 2>&1 # deniald itself logs to the journal
    case $(cat /run/denial-mode) in
      split)
        ${lib.optionalString (
          displayMiB != null
        ) "export LD_PRELOAD=${tools.limit-dumb}/lib/limit-dumb.so LIMIT_DUMB_MIB=${toString displayMiB}"}
        export GBM_BACKENDS_PATH=${gbm-dumb}/lib/gbm:/run/opengl-driver/lib/gbm
        export DENIAL_RENDER_DEVICE=/dev/dri/renderer GBM_ALWAYS_SOFTWARE=1
        exec ${lib.optionalString vendorKernel "${tools.old-kernel}/bin/old-kernel "}${denial}/bin/denial-session --no-xwayland
        ;;
      software)
        # One device and Mesa's own GBM. --software-rendering alone names a
        # driver, and Mesa then wants a render node beside a display-only
        # device; GBM_ALWAYS_SOFTWARE does not.
        export DENIAL_RENDER_DEVICE=/dev/dri/display GBM_ALWAYS_SOFTWARE=1
        exec ${denial}/bin/denial-session --no-xwayland --software-rendering
        ;;
    esac
  '';
  programs = ''
    with subtest("a program that wants Vulkan"):
        machine.succeed("systemd-run --user -M tablet@ --setenv=WAYLAND_DISPLAY=wayland-1 --setenv=RUST_LOG=info --unit=settings ${denial}/bin/denial-settings")
        machine.sleep(20)
        keep("settings.log", "journalctl -b --no-pager -o cat _SYSTEMD_USER_UNIT=settings.service")
        print(machine.succeed("cat /tmp/settings.log"))
        shoot("settings")

    with subtest("Mesa's software renderer on the display device"):
        denial("software")

    with subtest("the same without /dev/udmabuf, as on a kernel without CONFIG_UDMABUF"):
        machine.succeed("rm /dev/udmabuf; echo software > /run/denial-mode; systemctl restart getty@tty1")
        machine.wait_until_succeeds("journalctl -b --no-pager -o cat -t deniald | grep 'could not export the required Flutter native fence'", timeout=120)
  '';
  smallMemory = ''
    def pools():
        """Buffers after each step, newest last."""
        journal = machine.succeed("journalctl -b --no-pager -o cat -t deniald | grep -v audit")
        lines = [line for line in journal.splitlines() if "gbm-dumb" in line or "topology" in line or "no room" in line]
        print("\n".join(line[:300] for line in lines[-16:]))
        return [line for line in lines if "now " in line][-1]

    with subtest("the screens are configured again"):
        machine.succeed("pkill -USR2 -x deniald")
        machine.sleep(12)
        assert "now 2 buffers" in pools(), "two old buffers more would not fit"
        shoot("configured")

    with subtest("another virtual terminal and back"):
        machine.succeed("chvt 2; sleep 5; chvt 1; sleep 15")
        assert "now 3 buffers" in pools(), "two old and three new buffers fit"
        shoot("returned")
        machine.fail("journalctl -b --no-pager -o cat -t deniald | grep 'waiting for the display hardware'")
  '';
  twoBuffers = ''
    with subtest("the shell goes on with two buffers"):
        assert "no room for the whole output pool" in journal
        # A still screen draws nothing, so let a program move something.
        machine.succeed("systemd-run --user -M tablet@ --setenv=WAYLAND_DISPLAY=wayland-1 --unit=gears ${pkgs.mesa-demos}/bin/es2gears_wayland")
        machine.sleep(3)
        shown = machine.succeed("for i in $(seq 60); do grep -m1 'fb=' /sys/kernel/debug/dri/vkms/state; sleep 0.02; done").split()
        changes = sum(1 for old, new in zip(shown, shown[1:]) if old != new)
        print("framebuffers on the display:", set(shown), "changes in 60 looks:", changes)
        shoot("two-buffers")
        print(machine.succeed("journalctl -b --no-pager -o cat _SYSTEMD_USER_UNIT=gears.service"))
        assert len(set(shown)) == 2 and changes > 20, "the two buffers take turns"
        machine.succeed("pgrep -x deniald")
        machine.fail("journalctl -b --no-pager -o cat -t deniald | grep -e panicked -e 'ERROR deniald'")
  '';
in
pkgs.testers.runNixOSTest {
  name =
    "denial-dumb-buffers"
    + lib.optionalString vendorKernel "-old-kernel"
    + lib.optionalString (displayMiB != null) "-${toString displayMiB}M";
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
      pkgs.netpbm
      pkgs.xwayland # denial-session wants to find it, also with --no-xwayland
    ];
    systemd.packages = [ denial ];
    services.dbus.packages = [ denial ];
    fonts.packages = [ pkgs.dejavu_fonts ];
  };
  testScript = ''
    def keep(name, command):
        machine.succeed(f"{command} > /tmp/{name} 2>&1")
        machine.copy_from_machine(f"/tmp/{name}")

    def shoot(name):
        """What the display scans out, as a picture."""
        print(machine.succeed(f"kms-shot /dev/dri/display /tmp/{name}.ppm; pnmtopng /tmp/{name}.ppm > /tmp/{name}.png"))
        machine.copy_from_machine(f"/tmp/{name}.png")

    def denial(mode):
        """Start Denial, wait for its home screen, keep the evidence."""
        machine.succeed(f"echo {mode} > /run/denial-mode; systemctl restart getty@tty1")
        try:
            machine.wait_until_succeeds("grep -q 'allocated by = deniald' /sys/kernel/debug/dri/vkms/framebuffer", timeout=120)
            # The shell fades in.
            machine.sleep(15)
            keep(f"{mode}-kms-state.txt", "cat /sys/kernel/debug/dri/vkms/state /sys/kernel/debug/dri/vkms/framebuffer")
            keep(f"{mode}-maps.txt", "grep -h -e gbm -e gallium -e EGL /proc/$(pgrep -x deniald)/maps | awk '{print $6}' | sort -u")
            print(machine.succeed(f"cat /tmp/{mode}-maps.txt"))
            shoot(mode)
        finally:
            keep(f"{mode}-deniald.log", "journalctl -b --no-pager -o cat -t deniald --since \"$(systemctl show -P ActiveEnterTimestamp getty@tty1 | cut -d' ' -f2,3)\"")
            print(machine.execute(f"cat /tmp/denial-session.log; grep -v -e audit -e IMPORTANT /tmp/{mode}-deniald.log")[1])
        return machine.succeed(f"cat /tmp/{mode}-deniald.log")

    machine.wait_for_unit("multi-user.target")
    print(machine.succeed("ls -l /dev/dri /dev/udmabuf"))

    with subtest("the GBM backend"):
        print(machine.succeed("GBM_BACKENDS_PATH=${gbm-dumb}/lib/gbm gbm-contract /dev/dri/display 2>&1"))

    with subtest("each step of the path without a compositor"):
        print(machine.succeed("GBM_ALWAYS_SOFTWARE=1 GBM_BACKENDS_PATH=${gbm-dumb}/lib/gbm:/run/opengl-driver/lib/gbm ${path-check}/bin/gpu-path-check /dev/dri/display /dev/dri/renderer 2>&1"))

    with subtest("Denial through the GBM backend"):
        journal = denial("split")
        ${
          if vendorKernel then
            ''assert "now 2 buffers 23.9 MiB" in journal and "now 3 buffers" not in journal''
          else
            ''assert "now 3 buffers 35.9 MiB" in journal and "now 4 buffers" not in journal''
        }
        assert "scene imported output-local scanout directly" in journal

    ${
      if vendorKernel then
        twoBuffers
      else if displayMiB == null then
        programs
      else
        smallMemory
    }
  '';
}
