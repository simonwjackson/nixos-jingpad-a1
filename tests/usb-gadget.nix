# The way in over USB (../modules/usb-gadget.nix) in a virtual machine: the real configfs of
# Linux, and dummy_hcd as the cable between a gadget and a USB host in one kernel. Here the
# ramdisk has not made the gadget, so the service does. tests/vm has the other case.
{ pkgs }:
pkgs.testers.runNixOSTest {
  name = "jingpad-a1-usb-gadget";
  nodes.machine =
    { lib, pkgs, ... }:
    {
      imports = [ ../modules/usb-gadget.nix ];
      # The whole module wants the tablet's own architecture.
      options.hardware.jingpad-a1.enable = lib.mkEnableOption "the part under test";
      config = {
        hardware.jingpad-a1.enable = true;
        hardware.jingpad-a1.usbGadget.serialLogin = true;
        services.openssh.enable = true;
        users.users.alice = {
          isNormalUser = true;
          password = "a password";
        };
        networking.networkmanager.enable = true;
        boot.kernelModules = [
          "libcomposite"
          "usb_f_rndis"
          "usb_f_acm"
          "rndis_host"
          "cdc_acm"
        ];
        # The test loads it late, as a controller that appears late.
        boot.blacklistedKernelModules = [ "dummy_hcd" ];
        environment.systemPackages = [
          pkgs.dhcpcd
          pkgs.netcat
        ];
        virtualisation.memorySize = 1024;
      };
    };
  testScript = ''
    start_all()
    unit = "jingpad-usb"
    udc = "/sys/kernel/config/usb_gadget/jingpad/UDC"
    host = "02:a1:00:00:00:01"

    with subtest("it waits for the controller and holds up nothing"):
        machine.wait_for_unit("sshd.service")
        machine.succeed(f"test $(systemctl show {unit} -p ActiveState --value) = activating")
        # networkd can come minutes later, so the address must not need it.
        machine.succeed("systemctl stop systemd-networkd.service systemd-networkd.socket")
        machine.succeed("modprobe dummy_hcd")
        machine.wait_for_unit(f"{unit}.service")
        machine.succeed(f"test $(cat {udc}) = dummy_udc.0")
        machine.succeed("ip -4 addr show usb0 | grep -F 172.16.42.1/24")
        machine.succeed("systemctl start systemd-networkd.socket systemd-networkd.service")

    with subtest("a second run changes nothing"):
        start = machine.succeed(f"systemctl show {unit} -p ExecStart --value | grep -o 'path=[^ ]*' | cut -d= -f2").strip()
        machine.succeed(f"{start} | grep 'already on dummy_udc.0'")

    with subtest("the computer gets an address, no route, and SSH only"):
        machine.wait_for_unit("systemd-networkd.service")
        # The other end in a network of its own, so that nothing takes a short cut.
        machine.wait_until_succeeds(f"grep -l {host} /sys/class/net/*/address", timeout=60)
        port = machine.succeed(f"grep -l {host} /sys/class/net/*/address | cut -d/ -f5").strip()
        machine.succeed(f"ip netns add computer; ip link set {port} netns computer; ip netns exec computer ip link set lo up")
        machine.succeed(f"ip netns exec computer dhcpcd -4 -w -t 60 --nohook resolv.conf --nohook hostname {port}")
        machine.succeed(f"ip netns exec computer ip -4 addr show {port} | grep -E 'inet 172[.]16[.]42[.][12][0-9]/24'")
        machine.succeed("test -z \"$(ip netns exec computer ip route show default)\"")
        machine.succeed("ip netns exec computer nc -w 5 172.16.42.1 22 < /dev/null | grep SSH-2.0")
        machine.succeed("systemd-run --unit other-port nc -lk 8080")
        machine.wait_until_succeeds("nc -z 127.0.0.1 8080", timeout=30)
        machine.fail("ip netns exec computer nc -z -w 5 172.16.42.1 8080")

    with subtest("a person can log in on the serial port"):
        machine.wait_until_succeeds("test -c /dev/ttyACM0", timeout=30)
        # Without -echo the first prompt comes back as a name.
        machine.succeed("stty -F /dev/ttyACM0 raw -echo")
        machine.succeed("systemctl restart serial-getty@ttyGS0")
        machine.execute("timeout 120 cat /dev/ttyACM0 > /tmp/serial &")
        for text, answer in [("login:", "alice"), ("Password:", "a password"), ("alice@", "echo ran-as-$(id -un)")]:
            machine.wait_until_succeeds(f"grep -aF '{text}' /tmp/serial", timeout=60)
            machine.succeed(f"printf '%s\\n' '{answer}' > /dev/ttyACM0")
        machine.wait_until_succeeds("grep -a ran-as-alice /tmp/serial", timeout=60)
  '';
}
