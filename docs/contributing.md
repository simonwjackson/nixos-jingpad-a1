# Contributing

- **A result from a tablet is the best thing you can give.** See
  [hardware](hardware.md#tell-us).
- **Say what ran.** "Built", "ran in the virtual tablet", "passed a check on a tablet"
  and "a person used it" are four different things. Write the right one, in the patch
  and in the docs.
- **No personal setup.** Add an option for a choice that an owner makes, and nothing for
  one person's desktop, users or network.
- **Never commit firmware, keys, logs or backups of a tablet.** `.gitignore` has their
  names, and the check `scan` looks for them. Look at `git status` yourself too.
- **Only `userdata`, `recovery` and `boot` are ever written**
  ([storage](storage.md#the-partitions)). The check `scripts` holds the list of places
  that write.
- **`systemctl mask` does nothing on NixOS** with `--runtime`, because the units in `/etc` win
  over the ones in `/run`. Stop the unit, or change the configuration.
- Keep a file under 800 lines (Nix, shell) or 1,500 lines (C, Python), and say why in
  comments.
- Drivers belong into Linux in the end. A patch that only needs cleaning up is welcome
  there more than here.

## Checks

```sh
nix flake check --no-build          # evaluates everything
nix build .#checks.x86_64-linux.NAME
nix fmt
```

`nix flake check` without `--no-build` builds the kernel and takes long.

| Check | What | Needs |
| --- | --- | --- |
| `scan` | no keys, addresses, serial numbers, binary files or files that are too long | seconds |
| `scripts` | shellcheck, ruff, and the list of places that write to the storage | |
| `docs` | links, and that these pages have every option, patch, file and check | |
| `tools` | the program `jingpad` with an `adb`, a rescue and a ROM made of files | |
| `boot-image` | a good boot image passes `check.py`, and 18 damaged ones do not | |
| `write-boot-image` | the program on the tablet that writes one, with partitions made of files | |
| `touch` | the touchscreen gets its driver again at each new power of the panel | |
| `ssh-login` | the root image sees each system that nobody can log in to | |
| `rotate` | the program that turns the picture | |
| `wcn-logic` | the rings, frames and owners of the Wi-Fi driver, without hardware | |
| `example-evaluates` | the example with both kernels, each variant, and every option the other way | |
| `device-trees` | the device trees against the ones that ran ([kernel](kernel.md)) | the source of Linux |
| `kernel-config` | the configuration against the one that ran | the source of Linux |
| `usb-gadget` | the USB network, DHCP, the firewall and the serial login, with a virtual cable | KVM |
| `gpu-home-screen`, `gpu-small-memory`, `gpu-vendor-kernel` | Denial's home screen through this repository's graphics path, on virtual devices ([graphics](graphics.md#what-is-proven)) | KVM. The last two compile Denial |
| `gpu-trial` | the trial of Denial gives the screen back, whatever goes wrong | KVM, the same |
| `gpu-pacing-vendor-kernel`, `gpu-pacing-mainline` | how many frames a second Denial shows while a finger moves it ([graphics](graphics.md#frame-rate)) | KVM, the same |
| `gpu-shade` | Denial's shade can be read with this tablet's settings ([graphics](graphics.md#settings-for-this-tablet)) | KVM, the same |
| `gpu-session` | Denial starts by itself, without a GPU too. The power key turns the display off and on, nothing reaches sleep, and it comes back when it ends | KVM, the same |
| `gpu-vendor-egl`, `gpu-run` | the EGL layer and the program's environment. In `checks.aarch64-linux` | an aarch64 builder |
| `finished-images` | the finished boot images against the rules of the bootloader | a kernel |
| `kernel-variants` | the kernels `audio`, `ports` and `sleep`, with their modules | three kernels |
| `kernel-needs` | the kernel has what the firewall of the example asks for | a kernel |
| `virtual-tablet` | see below | a kernel |
| `perpetua-tree` | the device tree of [linux-perpetua](perpetua.md) against the one that ran | that kernel |
| `perpetua-handoff` | what that kernel makes of the bootloader's device tree | that kernel |
| `perpetua-device` | Perpetua's own rules for a device | that kernel |
| `perpetua-vm` | whole starts with a model of the PMIC, the panel and the amplifiers | that kernel |
| `perpetua-registers` | that both kernels write the same values to the hardware | both kernels |
| `perpetua-images`, `perpetua-kernel-needs`, `perpetua-virtual-tablet` | the last three checks of the other kernel, with this one | that kernel |

GitHub runs the evaluation and the checks above `usb-gadget`.

With the real `dtbo.img` of your backup you can repeat the most
important check for your own image:

```sh
python3 pkgs/boot-image/check.py IMAGE recovery --overlay backup-jingpad/dtbo.img
```

A change to a program that writes to the storage needs a case in the tests that fails
without it.

## The virtual tablet

`tests/vm` starts the finished images in QEMU: the real kernel, ramdisk, device mapper,
NixOS and tools. The disk has sectors of 4096 bytes, the partition names of the tablet,
and an f2fs from the program version of Android 10. The test goes this way:

1. start the rescue, look, back up, install, start NixOS, log in over the USB network,
2. let NixOS write its boot image into `recovery`, and start from the bytes that are there,
3. let one start fail, and find the rescue,
4. remove NixOS, and compare every other partition with its state before.

After each step both an old and a new `fsck.f2fs` look at the f2fs.

QEMU has no bootloader of the tablet, no PMIC, panel, GPU, touchscreen or Wi-Fi chip. So
this says nothing about them.

It needs no KVM and takes about 50 minutes. All of it passed on 2026-12-23 with Linux 7.3.6.

## A root image of the example

The example has no SSH key, so its root image does not build. With your own key:

```sh
nix build --impure -o root.img --expr '
  let flake = builtins.getFlake (toString ./.); in
  (flake.nixosConfigurations.example.extendModules { modules = [ {
    users.users.root.openssh.authorizedKeys.keyFiles = [ (/. + builtins.getEnv "HOME" + "/.ssh/id_ed25519.pub") ];
  } ]; }).config.system.build.jingpad-a1.rootImage'
```
