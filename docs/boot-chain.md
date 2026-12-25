# How the tablet starts

```
Power ─ bootloader (Unisoc U-Boot) ─┬─ boot      Android, or NixOS
                                    └─ recovery  the rescue, or NixOS
             Linux ─ /init ─┬─ the file /data/jingpad/root.img ─ NixOS
                            └─ the rescue
```

## The bootloader

> [!CAUTION]
> **A start by the bootloader is not safe yet, with either kernel:** after it, 3 to 100 of 114,228
> files were damaged in memory in most passes that read them from the internal storage, while the
> storage itself was clean and a start by a handover from the vendor's kernel showed next to none (one
> tablet, linux-perpetua, 2026-12-25; Linux 7.3.6 has the same storage driver. The cause is not known, and a first repair had no effect).

It is Unisoc's U-Boot in the tablet's flash. Nothing here replaces it. These facts come
from reading its code in the ROM `1.0.0002.011`. Those with a ✅ were also seen on the
tablet.

| Fact | Consequence here |
| --- | --- |
| ✅ An unlocked bootloader starts an image without checking the signature | The images are signed all the same, with the keys of the ROM, which are public |
| ✅ It copies the kernel to `0x80080000` and does not unpack it | The kernel must be raw, and with everything it must fit into 40 MiB (`recovery`) or 35 MiB (`boot`) |
| The device tree goes to `0x85400000`, the ramdisk to `0x85500000` | `check.py` compares every end with the next beginning |
| ✅ It ignores the command line in the image | The command line is in the device tree, `/chosen/bootargs`. U-Boot adds about 950 bytes |
| ✅ It puts the overlay from the partition `dtbo` over the device tree | Our device trees have the eight names that the overlay asks for. Without one of them U-Boot destroys the device tree and starts the kernel all the same, which then hangs before the time bomb |
| A command `boot-recovery` in the partition `misc` makes every start a recovery start, and no key changes that | `/init` removes it, as Android's recovery does |
| Its code sets the supply `dcdc-gen1` to 1.30 V. The vendor's kernel raises it to 1.35 V | Our PCIe driver takes 1.35 V only. That is the likely reason why the start of linux-perpetua had [no Wi-Fi and no Bluetooth](perpetua.md#the-first-start-by-the-bootloader) |
| `fastboot boot` does not start the image that it gets | An image must be written before it can start |
| ✅ Android's `fastboot` program hangs with it | `tools/jingpad/fastboot.py` sends the few commands itself |

`pkgs/boot-image/check.py` knows all of this and refuses an image that breaks a rule. It
runs in the build, before each write from the computer, and in the tests. With
`--overlay dtbo.img` it also puts the real overlay over the device tree. The overlay is
JingLing's, so it is not in this repository. The tests have one of their own with the
same names.

## The two images

| | Rescue image | Image of a system |
| --- | --- | --- |
| Build | `.#rescue-image` | `system.build.jingpad-a1.bootImage` |
| Device tree | `ud710-jingpad-a1-minimal`: the parts that ran in the one start from U-Boot | `ud710-jingpad-a1`: everything |
| Starts | the rescue | NixOS, and the rescue when that fails |

Both have the same kernel and the same ramdisk.

## The ramdisk

`device/init` is the first program. It does these things in this order:

1. **USB.** It makes a network card and a serial port, and gives the tablet the address
   `172.16.42.1`. It does not wait for the storage, the screen or udev.
2. It waits up to 20 seconds for the storage.
3. It removes `boot-recovery` from `misc`.
4. It makes every partition except the data partition read-only
   ([storage](storage.md#the-partitions)).
5. It starts NixOS from the root file, or stays as the rescue.

Before it starts NixOS it writes a mark on the root. NixOS takes it away when SSH runs.
If the mark is still there at the next start, the ramdisk stays in the rescue. So a
system that cannot be reached does not start twice.

It also leaves a process behind, the start guard. That one restarts the tablet ten minutes
later, unless SSH runs by then and `jingpad-started.service` ends it. It lives in memory, so
it works with a root that is broken.

The USB network stays up during the change to NixOS. The service `jingpad-usb` only looks
at it, and makes it again when it is gone.

## The time bomb and the watchdog

The power chip (PMIC) has a watchdog that resets the whole tablet. Three parts use it:

| Who | When | How long |
| --- | --- | --- |
| `jp.bomb=120` on the command line | Linux arms it while it reads its first words, before any driver | 120 seconds |
| the rescue | feeds it while it runs | |
| systemd in NixOS | takes it over and feeds it (`RuntimeWatchdogSec`) | 60 seconds without food end in a reset |

After such a reset the bootloader starts the partition `boot`. While that has Android, a
kernel that hangs costs you two minutes and not the tablet.

The bomb was seen to reset the tablet, and systemd was seen to feed it, both after a
handover from the vendor's kernel. In the one start of 7.3.6 from U-Boot the kernel armed it, and
nothing had to go wrong. linux-perpetua has started from U-Boot once too, on 2026-12-24. It
ran for 30 minutes, and then the trial restarted the tablet into the system in `boot`. Nobody
could reach it in that time, because Wi-Fi was missing. The start guard did not end it: it
only asks whether the SSH server runs, not whether there is a network.

Two more nets are for a system that runs and that nobody can reach, because systemd feeds
the watchdog then too:

| Net | Ends | When |
| --- | --- | --- |
| The rescue | a start that failed in the ramdisk | after 5 minutes without a computer on the cable (15 when you asked for the rescue) |
| The start guard | a start that does not get as far as SSH | 10 minutes after the ramdisk |
| `trial.enable` | every start, unless you stop `jingpad-trial.service` | after 30 minutes. When systemd does not restart the tablet in 90 seconds, the kernel does |

They restart the tablet into the partition `boot`.

**A restart can hang too.** When the display driver could not take the panel over, it crashes
in its own shutdown, and the restart stops there. So once a restart is decided, nothing feeds
the PMIC's watchdog any more, and it ends the hang:

| Who restarts | What ends a hang |
| --- | --- |
| The rescue, also with `jingpad android` | the PMIC, 120 seconds after its last food. So the 5 minutes can become 7 |
| The start guard, and the trial's last step | they use the kernel's emergency restart, which runs no driver's shutdown |
| systemd (`systemctl reboot`, the trial's first step) | the PMIC after 2 minutes (`RebootWatchdogSec`). In a trial the kernel is asked after 90 seconds |

Each of them ran in the virtual tablet after a panel that could not be taken over, and ended in
a reset with the mark "normal": the rescue 117 seconds after its decision, the emergency
restart after 3, and a restart by process 1, as systemd does it, after 50. That one crashes
too, but a kernel that loses process 1 panics, and restarts by itself (`panic=5`).

**What these nets do not catch:** a hang before the first words (a wrong device tree), a
partition with a broken image that the bootloader refuses, and an empty battery.

## The command line

`pkgs/default.nix` has the words that every start needs, with the reason for each. Add
yours with `boot.kernelParams`. They are part of the boot image, so a change needs
`jingpad-write-boot-image`. `check.py` refuses an image without the time bomb or without
the limit for the panel.
