# linux-perpetua

[linux-perpetua](https://github.com/denialwm/linux-perpetua) is Denial's phone kernel.
Its version here is 7.3.7, one minor release after the 7.3.6 of the other kernel in
this repository. `pkgs/kernel/perpetua` adds the JingPad A1 to it.

> [!CAUTION]
> linux-perpetua has not started on this tablet. Everything below that says "checked"
> was checked without one.

## Can it work?

Yes. The work on 7.3.6 moves over almost unchanged.

| Question | Answer |
| --- | --- |
| What applies unchanged | All drivers and all changes to drivers. Perpetua and the JingPad change 12 files both, and only three of them conflict: two Makefiles and one Kconfig, where both add a line at the end |
| What Perpetua's own Unisoc work covers | The UMS9230 of the DOOGEE T20 Mini: its clocks, resets and USB. The UD710 shares none of those blocks |
| What of it touches the JingPad | `drivers/clk/sprd/common.c` now asks for a clock called "enable" and stores its own data in every clock device. The JingPad's clock nodes name no such clock, and its GPU clock driver stores its data afterwards, so both work |
| What the JingPad would break for others | The change to `drivers/gpu/drm/sprd` replaces the SC9863A. No device in Perpetua uses it |
| Shared code that differs from 7.3.6 | The USB device controller (`dwc3/gadget.c`), `drm_panel.c`, `gpiolib.c`, the order of reserved memory, and 13 files of the Bluetooth core. The JingPad uses all of them |
| What cannot go in | `pvrsrvkm`, the PowerVR driver, is a vendor stack, which Perpetua refuses. It stays a module outside the tree, as does `jingpad_wcn` for Wi-Fi and Bluetooth |

### The device tree trap

U-Boot applies the vendor's `dtbo` overlay to the device tree of the boot image. A tree
without the right `/__symbols__` is destroyed by that, and the kernel then hangs before
it can arm a watchdog.

Perpetua's handoff removes the trap. The boot image carries the vendor's own tree,
which U-Boot fixes up and overlays every day. The kernel recognises it and boots the
tree that is built into the kernel. From the vendor's tree it takes the memory map, the
reservations, the ramdisk and a few words of the command line.
