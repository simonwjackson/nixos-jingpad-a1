# linux-perpetua

[linux-perpetua](https://github.com/denialwm/linux-perpetua) is Denial's phone kernel.
Its version here is 7.3.7, one minor release after the 7.3.6 of the other kernel in
this repository. `pkgs/kernel/perpetua` adds the JingPad A1 to it.

> [!CAUTION]
> linux-perpetua has run on one tablet, on 2026-12-24, with nobody watching and the panel dark:
> after a hand-over from the vendor's kernel for up to one hour, and once after a start by the
> bootloader, for 30 minutes and [without Wi-Fi](#the-first-start-by-the-bootloader). **Do not
> write it to the partition `boot` yet.** Everything below that says "checked" was checked
> without a tablet.

## Can it work?

Yes. The work on 7.3.6 moves over almost unchanged.

| Question | Answer |
| --- | --- |
| What applies unchanged | Every driver. The JingPad's patches and Perpetua's own changes meet in no driver file, only in lists: Kconfig, Makefiles, documentation. Three of those need a hand |
| What Perpetua's own Unisoc work covers | The UMS9230 of the DOOGEE T20 Mini: its clocks, resets and USB. The UD710 shares none of those blocks |
| What of it touches the JingPad | `drivers/clk/sprd/common.c` now asks for a clock called "enable" and stores its own data in every clock device. The JingPad's clock nodes name no such clock, and its GPU clock driver stores its data afterwards, so both work |
| What the JingPad would break for others | Patch 0020 turns `drivers/gpu/drm/sprd` from the SC9863A into the UD710. No device in Perpetua uses the SC9863A. For upstream the driver needs both |
| Shared code that differs from 7.3.6 | See [the risks](#the-risks) |
| What cannot go in | `pvrsrvkm`, the PowerVR driver, is a vendor stack, which Perpetua refuses. It stays a module outside the tree, as does `jingpad_wcn` for Wi-Fi and Bluetooth |

## What is here

| Where | What |
| --- | --- |
| `pkgs/kernel/perpetua/patches` | 26 patches. 1 and 2 are for Perpetua's own tools, 3 to 26 are the drivers of [the other kernel](kernel.md#the-patches), one subsystem each |
| `pkgs/kernel/perpetua/dts` | The device tree, as `ud710.dtsi`, `sc2730.dtsi` and the tablet |
| `pkgs/kernel/perpetua/ud710.config`, `kernel.config` | What the chip and the tablet need, on top of Perpetua's own fragments |
| `pkgs/kernel/perpetua/make-image.sh` | A boot image with the tablet's own device tree in it, for the second way below |
| `tests/perpetua` | The checks |

It is built with GCC 15, not with LLVM as Perpetua does it: every driver here, and the
GPU module, has only run when GCC built it.

```sh
nix build .#kernel-perpetua .#rescue-image-perpetua
```

A system takes it with `hardware.jingpad-a1.kernel.source = "perpetua"`. The other
kernel stays the default, and the way back: write its image again.

## Two ways to start it

U-Boot puts the overlay from the partition `dtbo` over the device tree in the boot
image. A tree without the right `/__symbols__` is destroyed by that, and 7.3.6 then
hangs before it can arm a watchdog ([boot-chain](boot-chain.md#the-bootloader)). There
are two ways around that trap, and this kernel can do both.

| | Our tree in the image | The tablet's own tree in the image |
| --- | --- | --- |
| Made by | `nix build .#rescue-image-perpetua`, and every system | `make-image.sh`, from your backup |
| What U-Boot changes | a tree with the eight names that the overlay wants | the tree that it changes every day |
| What the kernel uses | that tree | the tree that is built into it. From U-Boot's it takes the memory, the reservations, the ramdisk and a few words of the command line |
| Why | nothing of the vendor is in it | U-Boot's part is what it was made for |

The second way is Perpetua's *handoff*. The kernel takes it only when the tree names
this board (`sprd,ud710_3h10u`) and this panel. Three more things follow from it:

- **No usable tree at all.** 7.3.6 hangs for ever. This kernel starts with the built-in
  tree, arms the time bomb, writes its log into the memory that survives a reset, and
  resets the tablet.
- **The vendor's tree, but not recognised.** `make-image.sh` puts `jp.bomb=120` into it,
  so the tablet resets after two minutes. No log of such a start survives, because only
  our tree names the memory for it.
- **kexec.** The tree from `kexec --dtb` is used as it is.

## The device tree

`perpetua-tree` compares every property with the tree that ran on the tablet: 0
unexplained differences in 910 properties. `tests/perpetua/tree-differences.txt` has the
eight others with their reasons. All limits of the supplies are the same.

## Safety

Everything that can harm the tablet has to be as in 7.3.6. The check
`perpetua-registers` starts both kernels in the [virtual tablet](#the-virtual-tablet)
and compares every value that they write to a register.

| What | How it is checked |
| --- | --- |
| The time bomb, `jp.bomb=` | Its writes are the first ones of all, before any driver. When nobody feeds it, the PMIC resets the tablet after 120 seconds, with the mark "normal" |
| The PMIC watchdog | User space can take it over and gets its new deadline. Restart and panic end in a reset through the PMIC |
| Power off | The PMIC gets the order and its watchdog is off |
| The brightness limit | `max_brightness` is 0. Only the commands of the panel's setup and its ordered off reach it |
| The speaker amplifiers | Both reset lines are outputs, low, and nothing raises them again |
| Charging | The charger's chip gets no write at all, and the panel's supply only its switch |
| The other watchdog, in the chip | Off in the device tree, as in 7.3.6. U-Boot leaves it stopped, which the one start of 7.3.6 from U-Boot saw. A kexec test has to stop it first, as the tests of 7.3.6 did |
| All supplies | The same voltages and the same on and off as with 7.3.6 |

## What is checked

| Check | Result |
| --- | --- |
| `perpetua-tree` | 910 properties, 5 supplies, 0 problems |
| `perpetua-handoff` | The handoff keeps all 12 reservations, the memory and the ramdisk. It refuses another board and another panel, and leaves the tree of kexec alone |
| `perpetua-vm` | 10 starts: from U-Boot with either tree, kexec with either tree, a destroyed tree and an unknown one, and the ends restart, power off, panic, fed watchdog and hang |
| `perpetua-registers` | 164 registers after a kexec and 190 from U-Boot with the panel lit: all end with the value that 7.3.6 gives them. One can differ, the address of a page that the kernel picks when it runs |
| `perpetua-device` | Passes, with 191 accepted findings (below) |
| `perpetua-images` | The rescue and the system fit the bootloader's rules |
| `perpetua-kernel-needs` | The firewall and the modules that NixOS loads are there |
| `perpetua-virtual-tablet` | Passes on QEMU's own machine: the rescue, a backup, the installation, NixOS with SSH over the USB network, a restart, a start that fails, and the removal |

By hand, with files of the tablet that cannot be here: the handoff with the tree of the
stock `recovery` after the real overlay, and with the tree of the running vendor system.
The real overlay on our tree. Both images of `make-image.sh` against the stock ones,
field by field. Both modules load in the virtual tablet, and `pvrsrvkm` finds its device.

**Perpetua's own rules** (`devices/check`) have two complaints:

- 191 findings about the device tree. Perpetua has no description (binding) of any block
  of the UD710, and the names of the nodes are the ones that ran. They are in
  `tests/perpetua/dt-schema.known`. Upstream would ask for about 50 descriptions first.
- `max_level` of the panel is a module parameter, and Perpetua wants none that switches
  hardware on. This one limits it. It stays, because the limit must be the same as in
  7.3.6, and a person has to be able to change it while the system runs.

### The virtual tablet

`tests/perpetua/vm` is a machine for QEMU with 8 cores, the memory map of the tablet and
models of what the early kernel talks to: the PMIC with its watchdog, efuses and supplies,
the charger, the GPIO lines, the display controller with a lit panel, and a serial port.
It writes down every register access with a value. `uboot.state` and `kexec.state` are
what U-Boot and the vendor's kernel leave behind, from the logs of the tablet.

The model is as good as those logs. The two kernels that have run on the tablet run in
it too, with the messages that they gave there. It has no storage, USB, touchscreen, GPU,
sensor hub, radio or PCIe device behind their controllers, so those drivers only show
that they start and give up in the same way.

## What is not proven

**What ran on the tablet after a hand-over** (2026-12-24, the first two runs): the root for writing,
the PMIC watchdog, the display timing at 49.58 Hz with the panel dark, Wi-Fi with an address,
Bluetooth, the touchscreen's inputs, the buttons, the sensors after the hand-over, the GPU, and
[Denial](graphics.md#on-mainline) for 102 seconds. The restarts at the end went back to the
vendor's system. The image of this repository has the same kernel and the same two modules, byte
for byte.

A later run after a hand-over was about one hour of Denial as the session: no fault of the GPU,
Wi-Fi connected to the end, and the battery at 27.0 °C at most. That is converted by hand,
because [the kernel's own number is wrong](hardware.md#charging).

### The first start by the bootloader

On 2026-12-24, from the partition `recovery`, in a restart and not from power off. It started
at the first try. Nobody could log in, so this comes from its journal:

| Part | Result |
| --- | --- |
| The root, for writing | ran. SSH listened 8 seconds after the start of the kernel |
| The panel | the driver started it, and Denial set its mode, 1512x2072 at 49.57 Hz. It stayed dark, because the limit of the brightness is 0. Nobody has seen a picture |
| The GPU and Denial | the session started after 12 seconds and ran to the end |
| The way back | after 30 minutes the trial restarted the tablet, and the bootloader started the vendor's system from `boot` |
| Wi-Fi and Bluetooth | **did not come up.** "the chip is not on the PCIe bus" |
| The battery | read "discharging" with the cable in. 99 % after 4 minutes, and nothing lower was recorded until the end |

**Why there was no Wi-Fi, most likely.** Our PCIe driver takes the supply `dcdc-gen1` at 1.35 V
only. The bootloader's code sets 1.30 V. The vendor's kernel raises it, and that survives a
kexec, where we have read 1.35 V. In the virtual tablet, 1.30 V makes the driver refuse, and
1.35 V lets it go on. Nobody has read the value on the tablet after such a start, because the
kernel had already lost its first messages. A repair passed in the virtual tablet. **It has not been
tried on the tablet, and it is not in this version.**

**The battery.** After a hand-over it goes down too: from 100 to 92 % in one hour, with the cable
in and the charger's `online` at 1. There the charger stops after about 45 seconds, so nothing
keeps the battery from going on to empty. Nothing here controls the charging
([hardware](hardware.md#charging)).

So keep this kernel out of `boot`. From there it would start each time, with no Wi-Fi, and
maybe with a battery that empties, and the system in `boot` that is the way back would be gone.

### The risks

The rest is not proven. In the order of the risk:

| Risk | Why |
| --- | --- |
| USB as a device | It is the way in. The network over USB works in QEMU, but with another controller. On the tablet `drivers/usb/dwc3/gadget.c` differs in about 190 lines: it starts endpoints in another way and has a new recovery from errors. It also prints a few lines with "lavender-trace", which a test of another tablet left in Perpetua. Without USB a test still leaves its log in the memory that survives a reset |
| Bluetooth | 16 files of the core differ. It was powered and saw other devices; no connection was tried |
| The panel | `drm_panel.c` differs in about 160 lines. The order of the calls and every register write is the same in the virtual tablet. A real picture has nobody seen with either kernel |
| Timing | 1000 timer ticks per second, not 250 |
| Memory | Perpetua reserves the regions of the device tree in another order. All reservations are there, in both ways to start |
| GPIO | `gpiolib.c` differs in about 80 lines. It holds the speaker amplifiers in reset, which the virtual tablet confirms |

## The first tests on a tablet

Each step runs under the time bomb, and the next one only after the one before.

1. **kexec, nobody needs to be there.** The kernel from the vendor's running system, with
   the brightness limit 0 and the root that 7.3.6 uses. It must answer over USB, pass the
   same checks as 7.3.6, restart, and come back to the vendor's system.
2. **The same with the restart left out**, so the watchdog has to end it.
3. **The rescue from U-Boot, with a person there** and the partition `recovery` backed up:
   `nix build .#rescue-image-perpetua`, with the tablet still able to start `boot`.
4. **The system from U-Boot**, and only then the brightness limit. Done once, with
   the limit still at 0 and without Wi-Fi. It has to pass again, with Wi-Fi.
5. The second way (`make-image.sh`) when the first one works.

A step has failed when the tablet comes back without an answer. Its log is in
`/sys/fs/pstore` of the next start.

## Is it worth it?

As the kernel for every day: **not yet**. It does nothing for this tablet that 7.3.6 does
not do, apart from the safer start when U-Boot destroys the device tree, and 7.3.6 has
passed its tests on the tablet. It is worth keeping because it is the kernel that Denial's
other devices share, so a fix for one of them arrives here, and because the port is
small: no driver that it changes is one that Perpetua changes.
