<h1 align="center">nixos-jingpad-a1</h1>

<p align="center">NixOS on the JingLing JingPad A1.</p>

<p align="center">
  <a href="https://github.com/simonwjackson/nixos-jingpad-a1/actions/workflows/check.yml"><img src="https://img.shields.io/github/actions/workflow/status/simonwjackson/nixos-jingpad-a1/check.yml?branch=main&label=check" alt="check"></a>
  <img src="https://img.shields.io/badge/NixOS-unstable-5277c3?logo=nixos&logoColor=white" alt="NixOS unstable">
  <img src="https://img.shields.io/badge/device-JingPad%20A1-444" alt="device JingPad A1">
  <img src="https://img.shields.io/badge/SoC-UD710%20%2F%20T7510-444" alt="SoC UD710 / T7510">
  <img src="https://img.shields.io/badge/kernel-7.3.6-444" alt="kernel 7.3.6">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-444" alt="MIT"></a>
</p>

---

A NixOS module, a Linux 7.3.6 kernel, a boot image with a rescue system, and tools for
the JingPad A1. The company that made the tablet is gone, and its Android stays at
version 10. This is a present Linux for it.

NixOS lives in one file inside Android's data partition. The partition table does not
change, and Android can stay on the tablet.

> [!CAUTION]
> **Nobody has used this as their system yet.**
>
> - **A start by the tablet's bootloader is not safe yet, with either kernel**, and that is how the
>   rescue and an installed NixOS start: some files then arrive damaged in memory when they are read
>   from the storage (seen on one tablet with linux-perpetua; Linux 7.3.6 has the same driver for it).
> - The drivers have passed their checks on one tablet, in test runs of 12 to 70
>   minutes. In those runs the vendor's kernel started first and then handed over to this one.
> - The tablet's bootloader has started this kernel **once**, in a restart and not from
>   power off. SSH came up over the USB cable. The screen did not start.
> - It has started the second kernel, linux-perpetua, **once** too: the display, the GPU and
>   Denial ran, Wi-Fi and Bluetooth did not. Do not write that image to the partition `boot` yet
>   ([why](docs/perpetua.md#the-first-start-by-the-bootloader)).
> - **Nobody has seen a picture** of a mainline kernel. Every test ran with the backlight off.
> - Of the images that this repository builds, only one with linux-perpetua has run on a
>   tablet. The programs that install NixOS have not.

> [!WARNING]
> - Unlocking the bootloader erases all data of Android.
> - Linux does not control the charging of the battery.
> - A partition of this tablet with its radio calibration cannot be bought or downloaded
>   again. Make the backup in [docs/install.md](docs/install.md).
>
> Read [docs/install.md](docs/install.md) before you change anything.

## Use

```nix
inputs.nixos-jingpad-a1.url = "github:simonwjackson/nixos-jingpad-a1";
```

```nix
imports = [ nixos-jingpad-a1.nixosModules.default ];
hardware.jingpad-a1.enable = true;
users.users.root.openssh.authorizedKeys.keys = [ "ssh-ed25519 ..." ];
```

Start from [examples/configuration.nix](examples/configuration.nix). The root image
does not build for a system that nobody can log in to over SSH.

## Hardware

"Passes its checks" means that a program measured it on the tablet. It does not mean
that a person used it. [docs/hardware.md](docs/hardware.md) has the numbers.

| State | Hardware |
| --- | --- |
| ✅ Ran after a start by the bootloader, once | Storage (read-only), USB network and serial port, SSH, PMIC watchdog |
| 🧪 Passes its checks after a handover from the vendor's kernel | Display timing, Wi-Fi, Bluetooth, touchscreen and pen inputs, battery gauge, buttons, writable root |
| 🧪 The same | GPU: sway has drawn with it on this tablet |
| 👀 Somebody has used it, on the vendor's 4.14 kernel only | GPU and touchscreen: [Denial](https://github.com/denialwm/denial) through this repository's packages, for three minutes. The picture was clean and the colours were right, and swiping was slow. Without the shell's glass effect and with a small patch to Denial it now moves at 48.9 pictures per second, measured with nobody watching ([graphics](docs/graphics.md#frame-rate)) |
| 🧪 The same, and it cannot work without the vendor's kernel yet | Accelerometer, light and proximity sensors, turning the picture |
| 🔬 In a test kernel of its own | Microphones and silent playback, USB host mode, microSD, test levels of sleep |
| 🧪 With linux-perpetua after a start by the bootloader, once, for 30 minutes | Writable root, the panel (dark), GPU, [Denial](docs/graphics.md) as the session, and the way back to the vendor's system by itself |
| ❌ In that same start | Wi-Fi and Bluetooth did not come up. The battery read "discharging" with the cable in ([perpetua](docs/perpetua.md#the-first-start-by-the-bootloader)) |
| 🧪 With linux-perpetua after a handover | One hour of Denial with Wi-Fi, without a fault of the GPU. The battery went down from 100 to 92 % with the cable in |
| ❌ Not supported | On the mainline kernel, a picture that somebody has seen. Sound that somebody has heard, control of the charging |
| ❌ | Sleep, CPU frequency scaling, cameras, modem, GPS, fingerprint reader |

## Docs

| | |
| --- | --- |
| [install](docs/install.md) | Check the tablet, unlock it, build, back up, install, update |
| [recovery](docs/recovery.md) | The rescue system, a dark screen, the way back to Android |
| [hardware](docs/hardware.md) | Each part: what ran, for how long, and what is missing |
| [boot-chain](docs/boot-chain.md) | What the bootloader does, the ramdisk, the time bomb |
| [storage](docs/storage.md) | The root file inside Android's data, and the partitions that nothing may write |
| [firmware](docs/firmware.md) | The files of the stock system: which, why, from where |
| [kernel](docs/kernel.md) | The patches, the configuration, the three variants |
| [scope](docs/scope.md) | What the module sets, all options, what it leaves to you |
| [tracking](docs/tracking.md) | The pinned sources and how they move |
| [contributing](docs/contributing.md) | What goes here, and the tests |

The graphics path and the second kernel, linux-perpetua, have their own pages:
[graphics](docs/graphics.md) and [perpetua](docs/perpetua.md).

## Notes

- You build on x86_64 Linux, with an aarch64 builder for the small parts of the system.
  There is no binary cache.
- Firmware of JingLing, Unisoc and Imagination is never in this repository or in a
  build. The tablet takes it out of its own partitions.
- This stands on the work of others: the
  [UBports port](https://gitlab.com/ubports/porting/community-ports/android10/jingpad-a1)
  with the sources of the vendor's kernel and GPU driver, the
  [LineageOS port](https://github.com/lineageos-on-jingpad), and the
  [unlock page](https://deadman96385.github.io/jingpad-unlock/subut/) by Iscle and
  deadman96385.
- Our files are MIT. What goes into Linux is GPL-2.0 ([LICENSES](LICENSES/README.md)).
