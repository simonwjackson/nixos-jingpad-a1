# Install

Read this page to the end before you begin. Steps 1 to 4 change nothing on the tablet.
Step 5 erases Android's data. Step 6 is the first write by this repository.

**What is proven:** steps 1, 2, 5 and the start in step 7 have parts that somebody did by
hand on one tablet. The images and the installer of this repository have run only in a
[virtual tablet](contributing.md#the-virtual-tablet). You would be the first.

## What you need

- A JingPad A1 with the ROM `1.0.0002.011`. Android calls the tablet "JingPad C1".
  Everything here is known only for that ROM, because the firmware files and the
  overlay of the bootloader belong to it.
- An x86_64 Linux computer with Nix and flakes, and an aarch64 builder or
  `boot.binfmt.emulatedSystems = [ "aarch64-linux" ];`.
- A USB data cable, and a browser with WebUSB (Chrome or Chromium) for the unlock.
- A battery at 50 % or more. Linux does not control the charging.
- Nothing on the tablet that you still need.

## 1. Check the tablet

Turn on USB debugging in Android's developer options, connect the tablet, and run:

```sh
nix run github:simonwjackson/nixos-jingpad-a1#jingpad -- preflight
```

It only reads. It ends with `READY TO UNLOCK` or `ALREADY UNLOCKED`, or with `STOP:` and
the reason. Do not go on after a `STOP`.

## 2. Get the ROM

Find the file `S813_JingPad_C1_1.0.0002.011_user_202111011157` before you need it. It is
the way back to a complete Android. The company's servers are gone, so look in the
JingPad communities. The archive that was used here has this SHA-256:

```
2ff205833fdebf68ada747662d04be5fca85c89b831490a66b4d39dfb49f0ba3  S813_JingPad_C1_1.0.0002.011_user_202111011157.tar.xz
```

With the unpacked `.pac` file you can see that it has every file that Linux needs:

```sh
nix run github:simonwjackson/nixos-jingpad-a1#jingpad -- firmware ROM.pac rom-files
```

## 3. Write your configuration

```sh
nix flake new -t github:NixOS/templates#trivial my-jingpad
```

Copy [examples/configuration.nix](../examples/configuration.nix) into it and put in your
SSH key. A `flake.nix` for it:

```nix
{
  inputs.nixos-jingpad-a1.url = "github:simonwjackson/nixos-jingpad-a1";
  inputs.nixpkgs.follows = "nixos-jingpad-a1/nixpkgs";
  outputs = { nixpkgs, nixos-jingpad-a1, ... }: {
    nixosConfigurations.jingpad = nixpkgs.lib.nixosSystem {
      modules = [ nixos-jingpad-a1.nixosModules.default ./configuration.nix ];
    };
  };
}
```

Leave `trial.enable` and `panel.maxLevel` alone for the first starts.

## 4. Build

```sh
nix build github:simonwjackson/nixos-jingpad-a1#rescue-image -o rescue.img
nix build .#nixosConfigurations.jingpad.config.system.build.jingpad-a1.rootImage -o root.img
```

The first one is the boot image with the rescue. The second one is your system. Both
stop with a message when something does not fit the tablet.

## 5. Unlock the bootloader

**This erases all data of Android.** It needs no account and no waiting time.

1. In Android: `adb reboot bootloader`.
2. Open <https://deadman96385.github.io/jingpad-unlock/subut/> in Chrome.
3. *Connect*, choose the tablet, *Unlock*. Then confirm on the tablet with Volume Down.
4. Start Android once and go through its first setup, without an account. Android makes
   its data partition new in that start, and NixOS will live in it.
5. Turn on USB debugging again. Run `preflight` again. It must say `ALREADY UNLOCKED`.
6. Restart Android once from its menu. NixOS needs a data partition that Android closed
   well.

From now on the tablet shows a warning at each start.

## 6. Write the rescue into the partition recovery

This replaces Android's recovery. The partition `boot` keeps Android.

```sh
adb reboot bootloader
nix run github:simonwjackson/nixos-jingpad-a1#jingpad -- flash recovery rescue.img
```

The tool checks the image first, writes it, and switches the tablet off. It cannot
write any partition except `recovery` and `boot`.

**Do not start Android now.** Android 10 writes its own recovery back at each start. If
it did start, do this step again.

The normal program `fastboot` hangs with this bootloader, so the tool speaks to it
itself.

## 7. Start the rescue

1. Pull the USB cable out. With power on the cable the bootloader shows the charging
   screen and does not look at the keys.
2. Hold Volume Down, then press Power until the tablet starts. Keep Volume Down.
3. Let go when the logo is there, and connect the cable to the computer.

These keys come from reading the code of the bootloader. Nobody has pressed them for
this yet. If Android starts, switch it off and go back to step 6.

The screen stays dark or keeps the logo. That is normal. On the computer:

```sh
nix run github:simonwjackson/nixos-jingpad-a1#jingpad -- wait
```

`THE RESCUE ANSWERS` means that Linux runs. When nothing answers after two minutes, hold
Power for 15 seconds and read [recovery](recovery.md#nothing-answers).

## 8. Back up

```sh
nix run github:simonwjackson/nixos-jingpad-a1#jingpad -- backup backup-jingpad
```

It copies every partition except Android's system and data, about 0.5 GB, and compares
each copy with the tablet. **Keep it.** It has the calibration of the radios and the
addresses of this one tablet, and nobody can make these again. Do not show it to
anybody.

## 9. Install

```sh
nix run github:simonwjackson/nixos-jingpad-a1#jingpad -- install root.img --gib 32
```

This writes one file of 32 GiB into Android's data partition. It stops before the first
write when the partition is not in order. Android's own files stay, but this step has
never run on a tablet, so count on losing them ([storage](storage.md)).

## 10. Start NixOS

```sh
nix run github:simonwjackson/nixos-jingpad-a1#jingpad -- start
ssh root@172.16.42.1
```

SSH needs one or two minutes. Then look around:

```sh
systemctl --failed
journalctl -b -p warning
```

**The trial.** The tablet restarts by itself 30 minutes after each start, and then
Android starts. So a system with a dark screen and no network never locks you out. To
stay longer, run `systemctl stop jingpad-trial`.

**After each start of Android** its own recovery is back in the partition. Your NixOS is
still there. To start it again, do steps 6 and 7, and then this one.

The first picture has its own steps: [the screen](recovery.md#the-screen).

## 11. Let NixOS start by itself

The rescue in `recovery` waits for a computer. The boot image of your system starts
NixOS at once. In NixOS, write that one:

```sh
jingpad-write-boot-image /run/current-system/jingpad-boot-image recovery
systemctl reboot --reboot-argument=recovery
```

| Partition | A normal start | NixOS starts with |
| --- | --- | --- |
| `boot.partition = "recovery"` (default) | Android, **which writes its own recovery back** | `--reboot-argument=recovery`, or Volume Down at the start. After Android ran, step 6 again |
| `boot.partition = "boot"` | NixOS | Power. Android does not start any more |

Go to `"boot"` only when the system has started from `recovery` often enough for you to
trust it. Set `boot.partition = "boot";` and `trial.enable = false;`, switch, and then:

```sh
jingpad-write-boot-image /run/current-system/jingpad-boot-image boot
```

Keep the rescue image in `recovery` then. It is your way in.

`--reboot-argument=recovery` has not been tried with this kernel. The vendor's kernel
uses the same registers for it.

## Updates

Build on the computer and copy the system over the cable or Wi-Fi:

```sh
nixos-rebuild switch --flake .#jingpad --target-host root@172.16.42.1
```

A switch never writes a partition. When the kernel, the ramdisk or the command line
changed, it says so and prints the command that writes the new boot image:

```
The partition recovery has another boot image than this system.
```

With the old boot image the new system still starts, but the modules for the GPU, Wi-Fi
and Bluetooth do not fit another kernel. So write the image, then restart. The program
checks the image, saves what was there at the first time as
`/var/lib/jingpad/PARTITION-before.img`, and
reads back what it wrote.

## Uninstall

[Back to Android](recovery.md#back-to-android).
