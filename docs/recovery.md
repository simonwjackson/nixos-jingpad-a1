# When something is wrong

## The keys

| To get | Do |
| --- | --- |
| The tablet off, from anywhere | Hold Power for 15 seconds |
| A normal start (the partition `boot`) | Pull the cable out, press Power |
| The partition `recovery` | Pull the cable out, hold Volume Down, press Power. *Read in the bootloader's code, not tried* |
| The bootloader (fastboot) | From Android: `adb reboot bootloader`. From NixOS: `systemctl reboot --reboot-argument=bootloader` (*not tried*) |

With a cable that gives power, the bootloader shows the charging screen first. So pull
it out before a start.

A start that hangs ends by itself after 120 seconds ([the time
bomb](boot-chain.md#the-time-bomb-and-the-watchdog)). Then the tablet starts `boot`. The
one exception is a start that hangs before Linux has read its first words. Hold Power
for 15 seconds then.

## The rescue

The rescue is a small system in the ramdisk of the boot image. It runs when

- the image is the rescue image,
- there is no NixOS on the tablet, or its file does not pass the checks, or
- the last start of NixOS did not reach SSH.

It gives root to whoever is at the other end of the USB cable, without a password. The
same person could also write another boot image.

| Command on the computer | What |
| --- | --- |
| `jingpad wait` | wait until it answers |
| `jingpad info` | the kernel, the battery, and what is on the data partition |
| `jingpad start` | start NixOS, also after a start that failed |
| `jingpad logs DIRECTORY` | the kernel log, and the log of the start before |
| `jingpad shell` | a shell over telnet |
| `jingpad backup DIRECTORY` | copy the partitions |
| `jingpad install IMAGE` | write a new root. `jingpad remove` deletes it first |
| `jingpad android` | restart |

`jingpad` is `nix run github:simonwjackson/nixos-jingpad-a1#jingpad --`. The computer
gets the address by DHCP. If it does not, give the new network card `172.16.42.2/24`.

The serial port `/dev/ttyACM0` has a shell too, for a computer without the network card.

Without a computer on the cable the rescue restarts the tablet after 15 minutes, and after 5
when it runs because NixOS did not start.

## Nothing answers

| On the computer (`dmesg -w`) | State | Do |
| --- | --- | --- |
| A USB device `JingPad A1` | Linux runs | Look at the network settings of the computer. Use the serial port |
| `Unisoc` or `Spreadtrum`, a device with fastboot | The bootloader waits | `jingpad flash`, or hold Power for 15 seconds |
| A device with MTP or ADB | Android runs, and has replaced the recovery | [Step 6](install.md#6-write-the-rescue-into-the-partition-recovery) again |
| Nothing for three minutes | Linux did not start | Hold Power for 15 seconds, start Android, read the logs below |

The kernel log survives a restart in a part of the memory (ramoops). The next Linux that
starts shows it: `jingpad logs` in the rescue, and
`/var/lib/systemd/pstore` in NixOS. Without power it is lost, so do not hold Power when
you want the log.

## The screen

**Nobody has seen a picture with this kernel.** In the tests the display controller sent
49.57 pictures per second and the panel answered, with the backlight at 0. After the one
start by the bootloader the display driver stopped in the middle: a supply of the
panel did not switch off. The repair is in this repository and has not run since.

The panel is an OLED. It keeps a picture that stands still for hours. So the driver
starts with the brightness limit 0, and nothing raises it until you do.

The first look, over SSH, while you look at the panel:

```sh
dmesg | grep -iE 'roc1|panel|fpga|dsi'
jingpad-light 10 5     # level 10 for 5 minutes. Then the panel is dark again
jingpad-light off      # at once
```

`hardware.jingpad-a1.panel.maxLevel = 10;` makes it permanent. The panel then has that
brightness after each start, and nothing can make it brighter.

| You see | Do |
| --- | --- |
| The login text, in portrait | It works. Put `hardware.jingpad-a1.panel.maxLevel = 10;` into your configuration, and please [tell us](contributing.md) |
| Nothing | `jingpad-light off`, and look at the log. `do not retry` in it means that the driver stopped on purpose |
| Stripes, or one colour that stands still | `jingpad-light off` at once. A panel that shows nonsense for long can be damaged |

Rules for the panel:

- Keep the limit at 40 or below. The driver refuses more. That is a normal picture in a
  room, and about a sixth of the vendor's highest step.
- Let the screen turn off when nobody uses it. For sway that is `swayidle`. Denial does it itself.
- Do not let a bright bar stand still for hours.

The touchscreen gets its power from the panel. So `jingpad-touch.service` binds its driver
after the first picture and after each wake of the panel, one or two seconds later
(`journalctl -u jingpad-touch`).

## NixOS starts and something is missing

| Missing | Look at |
| --- | --- |
| Wi-Fi, Bluetooth | `journalctl -b -u jingpad-wireless -u jingpad-firmware`. After a crash of the chip's firmware only a restart helps |
| GPU | `dmesg \| grep -i pvr`, and [graphics](graphics.md) |
| Touch | `journalctl -b -u jingpad-touch` |
| Everything on the network | the USB cable: `ssh root@172.16.42.1` |

## Go back to an older NixOS

On the running tablet:

```sh
nixos-rebuild switch --rollback
jingpad-write-boot-image /run/current-system/jingpad-boot-image recovery
```

When the new system does not start, start the rescue, and in `jingpad shell`:

```sh
. /lib/jingpad/functions
open_root rw
ls /root/nix/var/nix/profiles
ln -sfn system-NUMBER-link /root/nix/var/nix/profiles/system
close_root
```

Then `jingpad start`. The kernel is the one of the boot image, so take a system that was
built with the same kernel, or write its image too.

## Back to Android

As long as `boot` was never written, a normal start is Android, and Android repairs its
recovery itself. To give back the space of NixOS, first run `jingpad remove` in the
rescue.

After `boot.partition = "boot"`, write the stock image from your backup:

```sh
jingpad flash boot backup-jingpad/boot.img --stock --replace-android
```

The unlocked bootloader and its warning stay. To put everything back, write the ROM with
the vendor's flash program for Windows. That was not tried here, and it can also write
the partitions with your calibration, so keep your backup.
