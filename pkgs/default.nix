# Everything that a system for the tablet is made of. `pkgs` is the package set of the
# tablet's system (aarch64-linux). The kernel, its modules and the images are built on
# x86_64-linux.
{ pkgs }:
let
  inherit (pkgs) lib;
  buildPkgs = import pkgs.path { system = "x86_64-linux"; };
  initramfs = import ./initramfs.nix {
    pkgs = buildPkgs;
    tablet = pkgs;
  };

  # The second kernel is linux-perpetua (../docs/perpetua.md). Until it is here, a
  # system with it evaluates and does not build.
  perpetua =
    if lib.pathExists ./kernel/perpetua/default.nix then
      import ./kernel/perpetua { pkgs = buildPkgs; }
    else
      (import ./kernel { pkgs = buildPkgs; }).overrideAttrs {
        pname = "linux-perpetua-jingpad-a1";
        buildPhase = "echo 'linux-perpetua is not in this repository yet'; exit 1";
      };

  # The words that every start needs. U-Boot adds its own behind them
  # (../docs/boot-chain.md).
  baseParams = [
    "rdinit=/init"
    # The time bomb, armed before the first driver.
    "jp.bomb=120"
    # The backlight stays off until somebody raises the limit: the screen can burn in.
    "panel_jingpad_lattice.max_level=0"
    # Linux has no driver for many parts whose clocks and power the bootloader left on.
    "clk_ignore_unused"
    "pd_ignore_unused"
    "panic=5"
    "console=tty0"
    "consoleblank=0"
  ];

  kernelSet = kernel: rec {
    inherit kernel initramfs baseParams;
    modules = import ./modules {
      pkgs = buildPkgs;
      inherit kernel;
    };
    makeBootImage =
      args:
      import ./boot-image (
        {
          pkgs = buildPkgs;
          inherit kernel initramfs;
          kernelParams = baseParams;
        }
        // args
      );
    # The first image on a tablet, and the way in when a system is broken. The smaller
    # device tree, and the words of the only start from U-Boot that has happened.
    rescue = makeBootImage {
      dtb = kernel.minimalDtb;
      kernelParams = baseParams ++ [
        "ignore_loglevel"
        "loglevel=8"
        "nohz=off"
        "jingpad.rescue"
      ];
    };
  };
in
{
  inherit initramfs;
  inherit (initramfs) extents;
  mainline =
    {
      variant ? null,
    }:
    kernelSet (
      import ./kernel {
        pkgs = buildPkgs;
        inherit variant;
      }
    );
  perpetua = kernelSet perpetua;
  makeRootImage = args: import ./root-image.nix ({ pkgs = buildPkgs; } // args);
}
