# The pinned sources and how they move

Everything is pinned, and a person moves each pin by hand. A new kernel needs a test on
a tablet.

| Source | Pinned in | What it gives |
| --- | --- | --- |
| Linux 7.3.6, kernel.org | `pkgs/kernel/default.nix` | the kernel that ran on the tablet |
| [bsp_module_gpu_jing](https://gitlab.com/ubports/porting/community-ports/android10/jingpad-a1/bsp_module_gpu_jing) at `d6d857c8` | `pkgs/modules/pvrsrvkm` | the GPU driver of the vendor, which our patches change for this kernel |
| the public keys of the ROM, [LineageOS on JingPad](https://github.com/lineageos-on-jingpad/android_device_jingpad_jade) at `df92d0d5` | `pkgs/boot-image/default.nix` | the signature in the boot images |
| nixpkgs | `flake.nix` | the compilers, busybox of the ramdisk, and the example system |

The patches for the kernel have no upstream repository. They are here
([kernel](kernel.md#the-patches)).

nixpkgs does not follow the newest one by itself. The graphics path loads the vendor's
libraries into programs of this nixpkgs, and both need the same versions
([graphics](graphics.md)). With `inputs.nixpkgs.follows = "nixos-jingpad-a1/nixpkgs"` you
keep the tested one.

## A new version of Linux

1. Change `version` and `hash` in `pkgs/kernel/default.nix`.
2. Build `device-trees` and `kernel-config`. A patch that does not fit stops the build,
   because they go in without any tolerance.
3. Read what changed in `drivers/gpu/drm/sprd`, `drivers/usb/dwc3`, `drivers/ufs`,
   `drivers/pci/controller/dwc` and `net/wireless`. The patches use functions from
   there.
4. Build the kernel and the three modules, then the check `virtual-tablet`.
5. Write in [kernel](kernel.md) that this version has not run on a tablet, until it has.

Another nixpkgs has another compiler, so it builds the kernel again. The kernel that ran
was built with GCC 15.
