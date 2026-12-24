# Denial as the session on the panel (modules/denial.nix) on a virtual display, with the GPU
# out of order: it starts by itself on the processor, the power key turns the display off and
# on, nothing reaches sleep, and it comes back when it ends.
{
  pkgs,
  denial ? pkgs.callPackage ../../pkgs/gpu/denial { },
}:
let
  tools = pkgs.callPackage ./tools.nix { };
  # The real program, without the parts of the PowerVR driver, which are for arm64 only.
  gbm-dumb = pkgs.callPackage ../../pkgs/gpu/gbm-dumb { };
  gpu-run = pkgs.callPackage ../../pkgs/gpu/run {
    inherit gbm-dumb;
    gbm-gralloc = gbm-dumb;
    libhybris = pkgs.emptyDirectory;
    ion-on-dma-heaps = pkgs.emptyDirectory;
  };
in
pkgs.testers.runNixOSTest {
  name = "denial-session";
  nodes.machine =
    { lib, ... }:
    {
      imports = [ ../../modules/denial.nix ];
      # The whole module wants the tablet's own architecture.
      options.hardware.jingpad-a1 = {
        enable = lib.mkEnableOption "the part under test";
        gpu.enable = lib.mkEnableOption "the GPU, which is not here";
      };
      config = {
        hardware.jingpad-a1 = {
          enable = true;
          denial = {
            enable = true;
            user = "alice";
            package = denial;
            settings.power.idleLockEnabled = false;
          };
        };
        # As on a tablet whose GPU does not start.
        systemd.services.jingpad-gpu = {
          wantedBy = [ "multi-user.target" ];
          serviceConfig.Type = "oneshot";
          script = "echo no GPU here; exit 1";
        };
        users.users.alice.isNormalUser = true;
        boot.kernelModules = [ "vkms" ];
        boot.kernelParams = [ "video=Virtual-1:1512x2072M@50" ];
        services.udev.extraRules = ''
          KERNEL=="udmabuf", GROUP="video", MODE="0660"
          SUBSYSTEM=="drm", KERNEL=="card*", DEVPATH=="*/vkms/drm/*", SYMLINK+="dri/display"
        '';
        # jingpad-gpu-run looks for the tablet's display driver.
        systemd.tmpfiles.rules = [
          "f /var/lib/jingpad/denial.env 0644 root root - DENIAL_DRM_DEVICE=/dev/dri/display\\nDENIAL_RENDER_DEVICE=/dev/dri/display\\n"
        ];
        hardware.graphics.enable = true;
        virtualisation = {
          cores = 4;
          memorySize = 3072;
          qemu.options = [ "-vga none" ];
        };
        environment.systemPackages = [
          gpu-run
          tools.kms-shot
          pkgs.netpbm
        ];
      };
    };
  testScript = ''
    def shown():
        machine.wait_until_succeeds("grep -q 'allocated by = deniald' /sys/kernel/debug/dri/vkms/framebuffer", timeout=180)

    def shoot(name):
        print(machine.succeed(f"kms-shot /dev/dri/display /tmp/{name}.ppm; pnmtopng /tmp/{name}.ppm > /tmp/{name}.png"))
        machine.copy_from_machine(f"/tmp/{name}.png")

    def dpms(state):
        machine.wait_until_succeeds(f"grep -x {state} /sys/class/drm/card*-Virtual-1/dpms", timeout=30)

    with subtest("it starts by itself, on the processor when there is no GPU"):
        machine.wait_for_unit("multi-user.target")
        shown()
        machine.sleep(15)
        shoot("home")
        journal = machine.succeed("journalctl -b --no-pager -o cat -t jingpad-denial -t deniald")
        print("\n".join(line[:300] for line in journal.splitlines() if "audit" not in line)[-6000:])
        assert "Denial draws on the processor" in journal
        machine.succeed("systemctl is-active jingpad-denial")
        assert "alice" in machine.succeed("loginctl list-sessions --no-legend"), "alice has a session"
        machine.succeed("loginctl list-sessions --no-legend | grep seat0")
        machine.fail("systemctl is-active getty@tty1")

    with subtest("the power key turns the display off and on"):
        dpms("On")
        for state in ("Off", "On", "Off", "On"):
            machine.send_key("power")
            dpms(state)
            machine.sleep(3)
        machine.succeed("pgrep -x deniald")

    with subtest("no way into sleep"):
        for way in ("suspend", "hibernate", "hybrid-sleep", "suspend-then-hibernate"):
            machine.fail(f"systemctl {way}")
        answer = machine.succeed("busctl call org.freedesktop.login1 /org/freedesktop/login1 org.freedesktop.login1.Manager CanSuspend")
        assert '"no"' in answer or '"na"' in answer, answer
        machine.succeed("systemctl show systemd-suspend.service -p ActiveState --value | grep -x inactive")

    with subtest("the defaults of this tablet, and the user's own values above them"):
        effective = "/run/user/$(id -u alice)/denial/settings.json"
        machine.succeed(f"grep -q '\"transparencyMode\": *\"off\"' {effective}")
        machine.succeed(f"grep -q '\"powerButtonAction\": *\"dpms\"' {effective}")
        machine.succeed("install -d -o alice ~alice/.config/denial; echo '{\"version\":29,\"appearance\":{\"transparencyMode\":\"glass\"}}' > /tmp/own; install -o alice /tmp/own ~alice/.config/denial/settings.json")
        machine.wait_until_succeeds(f"grep -q '\"transparencyMode\": *\"glass\"' {effective}", timeout=30)
        machine.succeed(f"grep -q '\"powerButtonAction\": *\"dpms\"' {effective}")

    with subtest("it comes back when it ends"):
        old = machine.succeed("pgrep -x deniald").strip()
        machine.succeed("pkill -KILL -x deniald")
        machine.wait_until_succeeds(f"pgrep -x deniald | grep -vx {old}", timeout=60)
        shown()
        machine.sleep(10)
        shoot("again")
  '';
}
