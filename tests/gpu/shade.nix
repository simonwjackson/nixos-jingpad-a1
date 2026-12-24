# Denial with this tablet's settings, installed as docs/graphics.md says: nothing of the
# home screen shows through its shade, so the shade can be read.
{
  pkgs,
  denial,
  settings ? ../../pkgs/gpu/denial/settings.json,
  # For a look at other settings.
  check ? true,
}:
let
  inherit (pkgs) lib;
  tools = pkgs.callPackage ./tools.nix { };
  gbm-dumb = pkgs.callPackage ../../pkgs/gpu/gbm-dumb { drivers = [ "vkms" ]; };
  session = pkgs.writeShellScript "denial-shade-session" ''
    mkdir -p ~/.config/denial
    touch ~/.config/denial/welcome
    install -m644 ${../../pkgs/gpu/trial/settings.json} ~/.config/denial/settings.json
    export XDG_SESSION_TYPE=wayland XDG_CURRENT_DESKTOP=Denial
    export DENIAL_SHELL_PROFILE=mobile DENIAL_NO_VULKAN=1 DENIAL_PLANES=off DENIAL_POLKIT_AGENT=0
    export GBM_ALWAYS_SOFTWARE=1 DENIAL_DRM_DEVICE=/dev/dri/display DENIAL_RENDER_DEVICE=/dev/dri/renderer
    export GBM_BACKENDS_PATH=${gbm-dumb}/lib/gbm:/run/opengl-driver/lib/gbm
    exec ${denial}/bin/denial-session --no-xwayland > /tmp/denial-session.log 2>&1
  '';
in
pkgs.testers.runNixOSTest {
  name = "denial-shade";
  nodes.machine = {
    boot.kernelModules = [
      "vkms"
      "vgem"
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
    environment.etc."xdg/denial/settings.json" = {
      source = settings;
      mode = "0444"; # a copy: Denial does not read a link
    };
    environment.etc."denial/outputs.conf".text = ''
      Virtual-1=0,0
      mode=Virtual-1,1512,2072,50000
      scale=Virtual-1,2
      system_bar=hidden
    '';
    environment.systemPackages = [
      tools.kms-shot
      pkgs.netpbm
      pkgs.xwayland
      pkgs.foot # an icon on the home screen
      (pkgs.callPackage ../../pkgs/gpu/trial/swipe.nix { })
    ];
    systemd.packages = [ denial ];
    services.dbus.packages = [ denial ];
  };
  testScript = ''
    def spread(name, x, y, width, height):
        """The largest difference inside a part of the picture, 0 to 255."""
        machine.copy_from_machine(f"/tmp/{name}.ppm")
        data = (machine.out_dir / f"{name}.ppm").read_bytes()
        pixels = data[len(data) - 1512 * 2072 * 3 :]
        rows = [pixels[(row * 1512 + x) * 3 : (row * 1512 + x + width) * 3] for row in range(y, y + height, 4)]
        return max(max(max(row[c::3]) for row in rows) - min(min(row[c::3]) for row in rows) for c in range(3))

    for name, x in (("notifications", 400), ("quick-settings", 1200)):
        with subtest(f"the shade with the {name}"):
            machine.succeed("systemctl restart getty@tty1")
            machine.wait_until_succeeds("grep -q 'allocated by = deniald' /sys/kernel/debug/dri/vkms/framebuffer", timeout=120)
            machine.sleep(12)
            machine.succeed(f"kms-shot /dev/dri/display /tmp/{name}-home.ppm; jingpad-swipe 1.5 {x}")
            machine.sleep(3)
            machine.succeed(f"kms-shot /dev/dri/display /tmp/{name}.ppm; pnmtopng /tmp/{name}.ppm > /tmp/{name}.png")
            machine.copy_from_machine(f"/tmp/{name}.png")
            # Under the last tiles. The wallpaper's bright band goes through this part.
            home, shade = (spread(picture, 100, 1905, 1100, 110) for picture in (f"{name}-home", name))
            print(f"RESULT {name}: the home screen spreads over {home} there, the shade over {shade}")
            assert home > 100, "the home screen is not there"
            ${lib.optionalString check ''assert shade < 24, "the home screen shows through the shade"''}
  '';
}
