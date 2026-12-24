# All tests (../docs/contributing.md). `light` needs neither a kernel nor a virtual
# machine, `virtual` needs KVM, `finished` needs a finished kernel, and `graphics` compiles
# a compositor. `tablet` runs on aarch64.
{
  pkgs,
  tabletPkgs,
  parts,
  tools,
  systems,
}:
let
  inherit (pkgs) lib;
  mainline = parts.mainline { };
  repository = lib.fileset.toSource {
    root = ../.;
    fileset = lib.fileset.fileFilter (file: !(file.hasExt "pyc")) ../.;
  };
  deviceTrees = import ./device-trees.nix {
    inherit pkgs;
    inherit (mainline) kernel;
  };
  # The real packer with a kernel that is only a header, so the checks of the finished
  # image run in minutes.
  image =
    args:
    import ../pkgs/boot-image (
      {
        inherit pkgs;
        kernel = deviceTrees.fakeKernel;
        initramfs = pkgs.writeText "ramdisk" "not a real one";
        kernelParams = mainline.baseParams;
      }
      // args
    );
  goodImage = image { };
  overlay = pkgs.runCommand "overlay.dtb" { nativeBuildInputs = [ pkgs.dtc ]; } ''
    dtc -q -@ -I dts -O dtb -o $out ${./boot-image/overlay.dts}
  '';
  gpuTests = import ./gpu { inherit pkgs; };
  python =
    name: inputs: script:
    pkgs.runCommand "check-${name}" { nativeBuildInputs = [ pkgs.python3 ] ++ inputs; } script;
in
{
  light = {
    # Nothing private and nothing proprietary, and no file that is too long.
    scan = python "scan" [ ] "python3 ${./scan.py} ${repository} | tee $out";

    inherit (deviceTrees) device-trees;

    boot-image =
      python "boot-image"
        (with pkgs; [
          android-tools
          dtc
        ])
        ''
          python3 ${./boot-image/test.py} ${../pkgs/boot-image/check.py} ${goodImage} ${overlay} | tee $out
          # The other partition, and the smaller tree with the words of the rescue.
          python3 ${../pkgs/boot-image/check.py} ${image { partition = "boot"; }} boot --overlay ${overlay}
          python3 ${../pkgs/boot-image/check.py} ${
            image { inherit (mainline.rescue) kernelParams; }
          } recovery --overlay ${overlay}
        '';

    write-boot-image =
      pkgs.runCommand "check-write-boot-image"
        {
          nativeBuildInputs = with pkgs; [
            diffutils
            util-linux
          ];
        }
        ''
          { echo '#!${pkgs.runtimeShell}'; echo 'set -euo pipefail'; cat ${../device/write-boot-image.sh}; } > write
          chmod +x write
          # The build has no root user, and these are files.
          sed -i 's/^\[ "$(id -u)" = 0 \] .*$/:/' write
          WRITE=$PWD/write GOOD=${goodImage} bash ${./write-boot-image.sh} | tee $out
        '';

    # The touchscreen gets its driver again at each new power of the panel.
    touch = pkgs.runCommand "check-touch" { } ''
      TOUCH=${../device/touch.sh} timeout 120 bash ${./touch.sh} | tee $out
    '';

    # Shell and Python: syntax, and the rules for programs that write.
    scripts =
      python "scripts"
        (with pkgs; [
          ruff
          shellcheck
        ])
        ''
          cd ${repository}
          shellcheck -s sh -P . -e SC2012,SC2034 device/{init,functions,serve,jingpad}
          for script in device/*.sh; do
            # writeShellApplication and systemd start them with these options.
            { echo '#!/usr/bin/env bash'; echo 'set -euo pipefail'; cat "$script"; } > "$TMPDIR/script"
            shellcheck -e SC2012 "$TMPDIR/script"
          done
          shellcheck -s bash tests/*.sh tests/tools/{cli.sh,adb}
          shellcheck -s sh -e SC2012 tests/vm/vm-init
          ruff check --no-cache --select E,F,W,I,B --ignore E501,B023 .
          # No program formats, partitions or flashes anything by another way.
          if grep -rnE '\b(mkfs|wipefs|sgdisk|gdisk|fdisk|sfdisk|parted|flash_image|erase_image|blkdiscard)\b' \
            device tools modules; then exit 1; fi
          # The places that write to storage: the recovery command in misc, the root file
          # (zeros, then the system), and the partition for the boot image.
          grep -rhoE '\bof="?\$[a-zA-Z{][^ "]*' device | sort > "$TMPDIR/writes"
          printf '%s\n' 'of="$dm' 'of="$misc' 'of="$target' 'of=$IMAGE.new' | sort | diff "$TMPDIR/writes" -
          grep -q 'WRITABLE = {"recovery": 41943040, "boot": 36700160}' tools/jingpad/__main__.py
          # The ramdisk and the system speak of the same cable.
          for value in 172.16.42.1 02:a1:00:00:00:01 02:a1:00:00:00:02 '"JingPad A1"'; do
            grep -qF "=$value" device/functions
            grep -qF "=$value" device/usb-gadget.sh
          done
          grep -qF '"172.16.42.1"' modules/usb-gadget.nix
          grep -qF '"172.16.42.1"' tools/jingpad/rescue.py
          touch $out
        '';

    tools =
      python "tools"
        [
          tools.jingpad
          tools.jingpad-firmware
          pkgs.android-tools
          pkgs.e2fsprogs
          pkgs.procps
        ]
        ''
          export PYTHONPATH=${../tools} PYTHONDONTWRITEBYTECODE=1
          mkdir -p images/{vendor/{etc,firmware},system}
          echo hello > images/vendor/etc/hello
          echo gpu > images/vendor/firmware/rgx.fw.signed.24.50.208.504
          for volume in vendor system; do
            truncate -s 8M images/$volume.img
            mkfs.ext4 -q -d images/$volume images/$volume.img
          done
          make_super() {
            lpmake --metadata-size 65536 --metadata-slots 2 --super-name super --device super:33554432 \
              --partition system:readonly:8388608 --image system=images/system.img \
              --partition vendor:readonly:8388608 --image vendor=images/vendor.img "$@"
          }
          make_super --sparse --output images/super.simg
          simg2img images/super.simg images/super.img
          python3 ${./tools/test_images.py} images

          sed 's|^export PATH=.*||; 1s|.*|#!${pkgs.busybox}/bin/busybox sh|' ${../device/serve} > serve
          chmod +x serve
          PATH=$PATH:${pkgs.busybox}/bin python3 ${./tools/test_rescue.py} "$PWD/serve"

          mkdir bin
          install -m755 ${./tools/adb} bin/adb
          patchShebangs bin
          # The program puts its own adb first, so the test gives it another one.
          sed "s|${lib.getBin pkgs.android-tools}/bin:|$PWD/bin:&|" ${lib.getExe tools.jingpad} > bin/jingpad
          chmod +x bin/jingpad
          PATH=$PWD/bin:$PATH GOOD=${goodImage} OVERLAY=${overlay} bash ${./tools/cli.sh}
          touch $out
        '';

    # The Wi-Fi driver's own logic: rings, lists, owners, frames.
    wcn-logic = pkgs.runCommandCC "check-wcn-logic" { nativeBuildInputs = [ pkgs.gawk ]; } ''
      cp -r ${../pkgs/modules/jingpad-wcn} wcn
      chmod -R u+w wcn
      bash ${./wcn-logic.sh} wcn | tee $out
    '';

    rotate = python "rotate" [ ] ''
      cp ${../pkgs/rotate}/* .
      timeout 300 python3 test.py | tee $out
    '';

    docs = python "docs" [ ] "python3 ${./docs.py} ${repository} | tee $out";

    ssh-login = import ./ssh-login.nix {
      inherit pkgs;
      inherit (systems) example;
    };
    example-evaluates = import ./evaluates.nix { inherit pkgs systems; };

    # The configuration of the kernel, with the one that ran on the tablet. It needs the
    # source of the kernel, and compiles only Kconfig.
    kernel-config = python "kernel-config" [ ] ''
      python3 ${./kernel/compare-config.py} ${./kernel/reference/daily.config} ${mainline.kernel.provenConfig} \
        ${mainline.kernel.kernelConfig} ${../pkgs/kernel/config/nixos.config} | tee $out
    '';
  };

  virtual = {
    usb-gadget = import ./usb-gadget.nix { inherit pkgs; };
  };

  graphics = {
    gpu-home-screen = gpuTests.vm;
    gpu-small-memory = gpuTests.vm-small-memory;
    gpu-vendor-kernel = gpuTests.vm-vendor-kernel;
    gpu-trial = gpuTests.trial;
    gpu-pacing-vendor-kernel = gpuTests.pacing-vendor-kernel;
    gpu-pacing-mainline = gpuTests.pacing-mainline;
    gpu-shade = gpuTests.shade;
    gpu-session = gpuTests.session;
  };

  tablet = {
    gpu-vendor-egl = (import ./gpu { pkgs = tabletPkgs; }).vendor-egl;
    gpu-run = (import ./gpu { pkgs = tabletPkgs; }).run;
  };

  finished = {
    # The finished images against everything that U-Boot does.
    finished-images =
      python "finished-images"
        (with pkgs; [
          android-tools
          dtc
        ])
        ''
          check() { python3 ${../pkgs/boot-image/check.py} "$@" --overlay ${overlay} | tee -a $out; }
          check ${mainline.rescue} recovery
          check ${systems.example.config.system.build.jingpad-a1.bootImage} recovery
          check ${systems.optionsOther.config.system.build.jingpad-a1.bootImage} boot
        '';
    # Each variant with the module that belongs to it.
    kernel-variants = pkgs.linkFarmFromDrvs "check-kernel-variants" [
      (parts.mainline { variant = "audio"; }).modules.jingpad-audio
      (parts.mainline { variant = "ports"; }).kernel
      (parts.mainline { variant = "sleep"; }).modules.jingpad-wcn-sleep
    ];
    kernel-needs = import ./kernel-needs.nix {
      inherit pkgs;
      system = systems.example.config;
    };
    # The tablet as far as QEMU can be one: the rescue, the installation, NixOS, SSH.
    virtual-tablet = import ./vm {
      inherit
        pkgs
        tabletPkgs
        parts
        tools
        ;
      inherit (systems) example;
    };
  }
  # linux-perpetua (../docs/perpetua.md).
  // lib.mapAttrs' (name: lib.nameValuePair "perpetua-${name}") (
    import ./perpetua {
      inherit pkgs;
      inherit (parts.perpetua) kernel;
      proven = mainline.kernel;
    }
  )
  # The checks of the finished system, with that kernel.
  // {
    perpetua-images =
      python "perpetua-images"
        (with pkgs; [
          android-tools
          dtc
        ])
        ''
          check() { python3 ${../pkgs/boot-image/check.py} "$@" --overlay ${overlay} | tee -a $out; }
          check ${parts.perpetua.rescue} recovery
          check ${systems.onPerpetua.config.system.build.jingpad-a1.bootImage} recovery
        '';
    perpetua-kernel-needs = import ./kernel-needs.nix {
      inherit pkgs;
      system = systems.onPerpetua.config;
    };
    perpetua-virtual-tablet = import ./vm {
      inherit
        pkgs
        tabletPkgs
        parts
        tools
        ;
      example = systems.onPerpetua;
      # The names of the arguments are the ones of the first kernel.
      mainline = parts.perpetua;
    };
  };
}
