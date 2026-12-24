# How many frames Denial shows while a finger moves its shell, on a display like the one of
# the vendor's 4.14 kernel: the panel runs at 49.57 Hz while its mode says 60, flips have
# no time, and the memory holds three buffers of which the console has one (vkms/). Half
# the panel's width and height, and this tablet's settings, without glass: Mesa on the processor must not be what limits
# the rate. deadline_to_fence in the output says how long a frame took.
{
  pkgs,
  denial,
  # Room for this many buffers beside the console's.
  buffers ? 2,
  # The mainline driver tells the truth about the mode and the flips.
  vendorKernel ? true,
  atLeast ? 40,
}:
let
  inherit (pkgs) lib;
  settings = pkgs.writeText "settings.json" (
    builtins.toJSON (
      lib.importJSON ../../pkgs/gpu/denial/settings.json
      // lib.importJSON ../../pkgs/gpu/trial/settings.json
    )
  );
  gbm-dumb = pkgs.callPackage ../../pkgs/gpu/gbm-dumb { drivers = [ "vkms" ]; };
  session = pkgs.writeShellScript "denial-pacing-session" ''
    mkdir -p ~/.config/denial
    touch ~/.config/denial/welcome
    install -m644 ${settings} ~/.config/denial/settings.json
    export XDG_SESSION_TYPE=wayland XDG_CURRENT_DESKTOP=Denial
    export DENIAL_SHELL_PROFILE=mobile DENIAL_NO_VULKAN=1 DENIAL_PLANES=off DENIAL_POLKIT_AGENT=0
    export DENIAL_RENDER_AUDIT=1 GBM_DUMB_LOG=1 GBM_ALWAYS_SOFTWARE=1
    export DENIAL_DRM_DEVICE=/dev/dri/display DENIAL_RENDER_DEVICE=/dev/dri/renderer
    export GBM_BACKENDS_PATH=${gbm-dumb}/lib/gbm:/run/opengl-driver/lib/gbm
    exec ${denial}/bin/denial-session --no-xwayland > /tmp/denial-session.log 2>&1
  '';
  width = 752;
  height = 1036;
  size = (width * 4 * height + 4095) / 4096 * 4096;
in
pkgs.testers.runNixOSTest {
  name = "denial-pacing-${toString buffers}${lib.optionalString vendorKernel "-vendor"}";
  nodes.machine =
    { config, ... }:
    {
      boot.extraModulePackages = [ (config.boot.kernelPackages.callPackage ./vkms { }) ];
      boot.kernelModules = [
        "vkms"
        "vgem"
        "uinput"
      ];
      boot.extraModprobeConfig = "options vkms region=${
        toString ((buffers + 1) * size)
      } export_needs_auth=1 panel_mhz=49574 ${lib.optionalString vendorKernel "untimed_flips=1"}";
      environment.etc."denial/outputs.conf".text = ''
        Virtual-1=0,0
        mode=Virtual-1,${toString width},${toString height},${if vendorKernel then "60" else "50"}000
        scale=Virtual-1,1
        system_bar=hidden
      '';
      boot.kernelParams = [
        "video=Virtual-1:${toString width}x${toString height}M@${if vendorKernel then "60" else "50"}"
      ];
      virtualisation = {
        cores = 6;
        memorySize = 4096;
        qemu.options = [ "-vga none" ];
      };
      services.udev.extraRules = ''
        SUBSYSTEM=="drm", KERNEL=="card*", DEVPATH=="*/vkms/drm/*", SYMLINK+="dri/display"
        SUBSYSTEM=="drm", KERNEL=="renderD*", DEVPATH=="*/vgem/drm/*", SYMLINK+="dri/renderer"
      '';
      hardware.graphics.enable = true;
      fonts.packages = [ pkgs.dejavu_fonts ];
      users.users.tablet = {
        isNormalUser = true;
        extraGroups = [
          "video"
          "input"
          "kvm"
        ];
      };
      services.getty.autologinUser = "tablet";
      environment.loginShellInit = ''if [ "$(tty)" = /dev/tty1 ]; then exec ${session}; fi'';
      environment.systemPackages = [
        pkgs.xwayland
        (pkgs.callPackage ../../pkgs/gpu/trial/swipe.nix { })
      ];
      systemd.packages = [ denial ];
      services.dbus.packages = [ denial ];
    };
  testScript = ''
    import re

    machine.wait_until_succeeds("grep -q 'allocated by = deniald' /sys/kernel/debug/dri/vkms/framebuffer", timeout=120)
    print(machine.succeed("cat /sys/kernel/debug/dri/vkms/framebuffer | grep -E 'framebuffer|allocated|size=' ; grep . /sys/module/vkms/parameters/*"))
    machine.sleep(10)
    machine.succeed("jingpad-swipe 20")
    journal = machine.succeed("journalctl -b --no-pager -o cat -t deniald")
    machine.succeed("journalctl -b --no-pager -o short-monotonic -t deniald > /tmp/deniald.log")
    machine.copy_from_machine("/tmp/deniald.log")
    print("\n".join(line[:200] for line in journal.splitlines() if "gbm-dumb" in line or "connected KMS" in line))
    assert "now ${toString buffers} buffers" in journal and "now ${toString (buffers + 1)} buffers" not in journal
    seconds = []
    for line in journal.splitlines():
        if 'source="output_scheduler"' in line:
            value = {k: float(v) for k, v in re.findall(r"(\w+)=([\d.]+)", line)}
            if value["interval_ms"] < 1200 and value["presentations"] >= 10:
                seconds.append(value["presentations"] * 1000 / value["interval_ms"])
                print("PACING", *(f"{k}={value[k]:.0f}" for k in ("presentations", "physical_presentations", "completion_interval_p50_us", "completion_interval_p95_us", "deadline_to_fence_p50_us", "deadline_to_fence_p95_us", "deadline_to_submit_p50_us")))
        if 'source="frame_scheduler"' in line:
            print("TICKS", *re.findall(r"(?:output_ticks|target_unavailable_ticks|render_requests)=\d+", line))
    seconds.sort()
    middle = seconds[len(seconds) // 2]
    print(f"RESULT frames per second while moving: {middle:.1f} (median of {len(seconds)} seconds)")
    assert middle >= ${toString atLeast}, "the shell moves at a part of the panel's rate"
  '';
}
