# The kernel

Linux 7.3.6 from kernel.org, 23 patches, two device trees and a configuration. Nix builds
it on x86_64 with GCC for arm64. All drivers are built in. The only modules are the GPU,
Wi-Fi with Bluetooth, and the sound card for tests (`pkgs/modules`).

```sh
nix build .#kernel          # 11 and 19 minutes with 4 cores, two measured builds
nix build .#checks.x86_64-linux.device-trees .#checks.x86_64-linux.kernel-config
```

The other kernel is linux-perpetua ([perpetua](perpetua.md)), with
`hardware.jingpad-a1.kernel.source = "perpetua"`.

## What ran, and what this is

The patches here are the ones of the kernel that ran on the tablet, put into order. The
work on them happened somewhere else, so three checks compare the result:

| What | Compared with what ran | Result |
| --- | --- | --- |
| Configuration of the device (`config/tablet.config`) | every option | the same: 3191 options |
| Device tree of the system | every property | the same, except the points in `tests/kernel/daily-differences.txt`. Each has its reason |
| Device tree of the rescue | the tree of the one start from U-Boot | the same, with `tests/kernel/cold-differences.txt` |
| Code of the drivers | read, without comments | the same. Parts that were only for debugging are gone |
| Size | 41.6 MiB, with every platform | 27.4 MiB. It fits into both partitions |
| Names in the finished kernel (`System.map`) | the list of the kernel that ran | every new name belongs to an option in `config/nixos.config`. Of the drivers for the tablet two are gone, both for tests |

**Three things have never run on the tablet:**

- `config/nixos.config`. It adds what NixOS asks for: the firewall, quota and encryption
  for Android's f2fs, FUSE, exFAT, uinput, Bluetooth input devices, and routing for a VPN. It also takes the
  other 55 chip families out, because the kernel must fit into `recovery`.
- Patch 0023. It makes the PCIe driver wait for a shared power domain, which can sleep
  after a start from U-Boot.
- The drivers for PCIe, GPU, touch and Bluetooth after a start from U-Boot. The rescue
  leaves them out. The system has them.

## The patches

| Patch | What | Tested |
| --- | --- | --- |
| `clk-sprd-pll-integer-unit` | the CPU clocks read ten times too high | ran |
| `clk-sprd-ud710` | the clock controllers of the chip | ran |
| `pinctrl-sprd-offsets`, `pinctrl-sprd-ud710` | its pins | ran |
| `ufs-ud710` | the internal storage | ran |
| `usb-dwc3-ud710` | USB as a device | ran, also from U-Boot |
| `gpio-eic-sprd-banks` | the lines of the keyboard dock and the microSD detect | ran |
| `gpio-sprd-touch-handoff` | a touch interrupt that another kernel left on | ran |
| `gpio-sprd-get-direction` | the direction of a pin, for the speaker amplifiers | ran |
| `iommu-sprd-high-memory` | memory above 4 GiB | ran |
| `watchdog-early-arm` | the time bomb, `jp.bomb=` | ran, also from U-Boot |
| `watchdog-sc2730` | the PMIC watchdog for systemd | ran |
| `spi-sprd-adi-restart` | restart and power off | restart ran. Power off, and the modes recovery and bootloader, not tried |
| `power-sc27xx-fgu-sc2730` | the battery gauge | ran |
| `power-sc2703-status` | reads the charger. It controls nothing | ran |
| `regulator-sc2703-display` | the supply of the panel | ran. From U-Boot it stopped once, the repair did not run |
| `fpga-crosslink-nx` | the bridge chip of the panel | ran |
| `drm-sprd-ud710` | the display controller | ran. The same for U-Boot |
| `drm-panel-jingpad` | the panel, with the brightness limit | ran, always dark |
| `pci-ud710` | the bus of the Wi-Fi chip | ran |
| `mailbox-sprd-ud710`, `iio-sensor-hub` | the motion sensors, after a handover only | ran |
| `pci-ud710-wait-for-ipa` | see above | not tried |

"Ran" is after a handover (kexec) from the vendor's 4.14 kernel, except where it says
U-Boot. [hardware](hardware.md) has the results.

## The three variants

`hardware.jingpad-a1.kernel.variant` adds one part for tests. Each ran on the tablet
alone, so there is one at a time.

| Variant | Adds | State |
| --- | --- | --- |
| `"audio"` | the audio DSP, the codec, both microphones, silent playback | Passed its checks. It needs a handover from the vendor's kernel. **No sound came out of a speaker yet**, and the driver lets out only one quiet tone of 0.2 seconds |
| `"ports"` | USB host mode on request, the state of the USB-C port, the microSD slot | Passed its checks in one run: the port changed to host and back, and a card was read. The tablet gives no power to a USB device |
| `"sleep"` | the five test levels of `/sys/power/pm_test` | All five passed. **The tablet has never slept**: the last step into the firmware was never made |

## CPU, memory, power

There is no CPU frequency scaling: the controller for the CPU voltage has no driver in
Linux. The cores stay at the speed that they have at the start. Idle cores wait in the
simplest state (WFI). So the tablet probably uses more power than with Android. Nobody
has measured it.

## Change the kernel

- Patches: a new file with the next number in `pkgs/kernel/patches`, with a text that
  says why and whether it ran.
- Options: `config/nixos.config`. The build stops when Kconfig does not take one.
- Device trees: `pkgs/kernel/dts`. Then run the check `device-trees`. It tells you every
  property that differs from what ran, and asks for a reason in the text file.
- The image must stay below the limits of the bootloader ([boot-chain](boot-chain.md)).
  The build checks this.
