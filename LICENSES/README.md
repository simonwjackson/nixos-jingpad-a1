# Licences

The Nix code, the scripts, the tools and the docs are MIT (`../LICENSE`), except these
files:

| Path | Licence | Origin |
| --- | --- | --- |
| `pkgs/kernel/patches`, `pkgs/kernel/variants` | GPL-2.0-only (`GPL-2.0-only.txt`) | patches to Linux. Some are ports of the vendor's 4.14 drivers from the [UBports kernel](https://gitlab.com/ubports/porting/community-ports/android10/jingpad-a1/kernel-jingpad-a1), the rest is new. Each patch says which |
| `pkgs/kernel/dts`, `pkgs/kernel/config` | GPL-2.0-only | device trees and configuration. The addresses come from the vendor's device tree |
| `pkgs/modules/jingpad-wcn` | GPL-2.0-only | a new driver, written after the vendor's GPL drivers |
| `pkgs/modules/jingpad-audio` | GPL-2.0-only | the same |
| `pkgs/modules/pvrsrvkm/patches` | GPL-2.0-only, like the files that they change (these are "Dual MIT/GPLv2") | changes to Imagination's driver for the PowerVR GPU |
| `pkgs/gpu/libhybris/patches` | as the file that each one changes: Apache-2.0 (`Apache-2.0.txt`), BSD or MIT | changes to [libhybris](https://github.com/libhybris/libhybris) |
| `pkgs/gpu/denial/two-scanout-buffers.patch` | GPL-3.0-or-later (`GPL-3.0-or-later.txt`) | a change to the compositor of [Denial](https://github.com/denialwm/denial) |
| `tests/kernel/reference` | GPL-2.0-only | device trees and a configuration that ran on the tablet |
| `tests/boot-image/overlay.dts` | MIT | written here. It is not the overlay of the stock ROM |

The builds download more, and copy nothing of it into this repository:

| Source | Licence |
| --- | --- |
| [Linux 7.3.6](https://cdn.kernel.org) | GPL-2.0-only |
| [bsp_module_gpu_jing](https://gitlab.com/ubports/porting/community-ports/android10/jingpad-a1/bsp_module_gpu_jing) | Dual MIT/GPLv2 |
| the public signing keys of the ROM, from [LineageOS on JingPad](https://github.com/lineageos-on-jingpad/android_device_jingpad_jade) | published by that project |

The firmware of the tablet belongs to JingLing, Unisoc, Imagination and Lattice. It is
never in this repository, in a build output or in an image that you build here
([firmware](../docs/firmware.md)).
