# What the module does, and what it leaves to you

`hardware.jingpad-a1.enable = true` gives a system that starts on the tablet and that
you can reach over the USB cable. It does not choose users or a network, and a desktop only
when you turn on `denial.enable`.

## In the module

| Area | What | File in `modules/` |
| --- | --- | --- |
| Kernel | Linux 7.3.6 or linux-perpetua, cross-built on x86_64 | `default.nix` |
| Boot | the boot image, the root from the ramdisk, no initrd of NixOS, a hint when a new boot image is needed | `boot.nix` |
| Watchdog | systemd feeds the PMIC watchdog. A restart after 30 minutes, unless you stop it ([boot-chain](boot-chain.md#the-time-bomb-and-the-watchdog)) | `watchdog.nix` |
| USB cable | a network card with a fixed address and DHCP, and a serial port | `usb-gadget.nix` |
| SSH | on, and without waiting for the network | `ssh.nix` |
| Firmware | the files of the stock system, taken from the tablet's own partitions | `firmware.nix` |
| Panel and touch | the brightness limit, and the touchscreen after the first picture | `panel.nix` |
| Wi-Fi and Bluetooth | the start of the chip with the tablet's own addresses, NetworkManager, BlueZ | `wireless.nix` |
| Sensors | the sensors and the turning picture, after a handover only | `sensors.nix` |
| Sound | the test card of the kernel variant `audio` | `audio.nix` |
| Graphics | the GPU driver and the vendor's libraries ([graphics](graphics.md)) | `gpu.nix` |
| Session | the compositor Denial for one user, and no way into sleep ([graphics](graphics.md#the-session)) | `denial.nix` |
| Root image | what `jingpad install` writes | `installer.nix` |

## Options

All are under `hardware.jingpad-a1`.

| Option | Default | What |
| --- | --- | --- |
| `enable` | `false` | the whole module |
| `kernel.source` | `"mainline"` | `"mainline"` or `"perpetua"` ([kernel](kernel.md), [perpetua](perpetua.md)) |
| `kernel.variant` | `null` | `"audio"`, `"ports"` or `"sleep"`: one more part, for tests ([kernel](kernel.md#the-three-variants)) |
| `boot.partition` | `"recovery"` | the partition that NixOS starts from, or `"boot"` ([install](install.md#11-let-nixos-start-by-itself)) |
| `trial.enable` | `true` | restart by itself after a while |
| `trial.minutes` | `30` | how long that is |
| `usbGadget.enable` | `true` | the network and the serial port on the USB cable |
| `usbGadget.serialLogin` | `false` | a login prompt with a password on the serial port |
| `panel.maxLevel` | `0` | the highest brightness, 0 to 40, and the one after a start. 0 is dark ([recovery](recovery.md#the-screen)) |
| `wireless.enable` | `true` | Wi-Fi and Bluetooth |
| `gpu.enable` | `false` | the PowerVR GPU for a compositor, with the vendor's libraries ([graphics](graphics.md)) |
| `gpu.androidFiles` | `"/var/lib/jingpad/android"` | the directory on the tablet for those libraries. The first start fills it from the partition `super` |
| `denial.enable` | `false` | Denial on the panel from the start of the tablet on ([graphics](graphics.md#the-session)) |
| `denial.user` | | who is logged in there, without a password |
| `denial.package` | Denial 0.7.7 with two patches | your own Denial. It needs the same patches |
| `denial.settings` | no glass, no sleep | the defaults of Denial's settings. The user's own ones win |
| `sensorHub.enable` | `false` | the sensors, after a handover from the vendor's kernel |
| `sensorHub.rotateSwayOf` | `null` | the user whose sway picture turns with the tablet |

Read-only: `kernel.package`.

`config.system.build.jingpad-a1` has what you build: `rootImage`, `bootImage`, `rescue`
and `kernel`.

## Left to your configuration

- SSH keys. The root image does not build without one.
- Users, a desktop, Tailscale and the like.
- `nix.settings.max-jobs = 0` and remote builders, so that the tablet does not build.
- Idle rules for the screen. The panel is an OLED.

## Not supported

| What | Why |
| --- | --- |
| Another ROM than `1.0.0002.011` | Other firmware files, and perhaps another overlay and another bootloader. Nobody has looked |
| Wi-Fi channels outside the US list | The firmware needs a channel table, and only the one for the US is known to work. **Do not use Wi-Fi where channels 36 to 48 and 149 to 165 are not allowed** |
| Two variants at once | They have never run together |
| `boot.initrd` | The ramdisk is this repository's own |
| A full disk encryption | The ramdisk cannot ask for a password on a dark screen |
| Building on the tablet | It works, but it is hot and slow |
| A binary cache | Nobody runs one. The outputs hold no firmware, so you may |
