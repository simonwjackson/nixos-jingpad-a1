# linux-perpetua 7.3.7 for the JingPad A1: Perpetua's tree with this directory on
# top (../../../docs/perpetua.md).
#
# `pkgs` is an x86_64-linux package set. The kernel is cross-compiled with GCC and
# not with LLVM as Perpetua's own documentation does: every driver here, and the GPU
# driver that is built outside this tree, has only run when GCC 15 built it.
{ pkgs }:
let
  inherit (pkgs) lib;
  # The integration tag that nixos-nx809j and nixos-gts9uwifi also use.
  src = pkgs.fetchFromGitHub {
    owner = "recompithecus";
    repo = "perpetuum";
    rev = "86aaf6d01cf0958128df1aae92baed101938cbc3";
    hash = "sha256-8FYa49cgaFDMnnrRCwr997uEYxhgroT7otX6HFCYAsA=";
  };
  version = "7.3.7";
  modDirVersion = "${version}-perpetua";
  cross = pkgs.pkgsCross.aarch64-multiplatform.stdenv.cc;
  dtb = "sprd/ud710-jingling-jingpad-a1.dtb";

  # Only what goes into the kernel, so another change here does not rebuild it.
  tablet = lib.fileset.toSource {
    root = ./.;
    fileset = lib.fileset.unions [
      (lib.fileset.maybeMissing ./dt-schema.known)
      ./prepare.sh
      ./patches
      ./dts
      ./ud710.config
      ./device
      ./kernel.config
    ];
  };

  # The whole tree, for the kernel, for modules and for Perpetua's own checks.
  source =
    pkgs.runCommand "linux-perpetua-${version}-jingpad-a1-source" { nativeBuildInputs = [ pkgs.perl ]; }
      ''
        cp -r ${src} $out
        chmod -R u+w $out
        bash ${tablet}/prepare.sh $out
        patchShebangs $out/scripts $out/devices
      '';

  nativeBuildInputs = with pkgs; [
    cross
    bc
    bison
    flex
    kmod
    openssl
    pahole
    perl
    pkg-config
    python3
    rsync
    zstd
  ];
  buildInputs = with pkgs; [
    elfutils
    openssl
    zlib
  ];
  # Kbuild runs these on the build host.
  hostFlags = ''export HOSTLDFLAGS="-Wl,-rpath,${lib.getLib pkgs.openssl}/lib -Wl,-rpath,${lib.getLib pkgs.elfutils}/lib"'';
  makeFlags = "-C ${source} ARCH=arm64 CROSS_COMPILE=${cross.targetPrefix}";

  # What NixOS modules read about the configuration, so that an evaluation builds no
  # kernel. The build compares it with the real one.
  facts = {
    CONFIG_MODULES = "y";
    CONFIG_SECURITY_LANDLOCK = "y";
    CONFIG_IP_NF_MATCH_RPFILTER = "m";
    CONFIG_LSM = ''"landlock,yama,bpf"'';
    CONFIG_ARCH_MMAP_RND_BITS_MAX = "33";
    CONFIG_ARCH_MMAP_RND_COMPAT_BITS_MAX = "16";
  };
  configfile = builtins.toFile "jingpad-a1-perpetua-facts.config" (
    lib.concatStrings (lib.mapAttrsToList (name: value: "${name}=${value}\n") facts)
  );
in
(pkgs.linuxManualConfig {
  inherit version modDirVersion configfile;
  src = source;
  config = lib.mapAttrs (_: lib.replaceStrings [ "\"" ] [ "" ]) facts;
  # The build host. The output is arm64.
  extraMeta.platforms = [ "x86_64-linux" ];
}).overrideAttrs
  (old: {
    pname = "linux-perpetua-jingpad-a1";
    outputs = [
      "out"
      "dev"
    ];
    phases = [ "buildPhase" ];
    inherit nativeBuildInputs buildInputs;
    dontStrip = true;
    buildPhase = ''
      ${hostFlags}
      export KBUILD_BUILD_USER=nixos KBUILD_BUILD_HOST=nixos KBUILD_BUILD_VERSION=1
      export KBUILD_BUILD_TIMESTAMP="$(date -u -d "@$SOURCE_DATE_EPOCH")"
      # Everything outside the tree is found through $obj, so that the paths in the
      # debug data do not depend on the build.
      obj=$PWD/obj
      mkdir "$obj"
      kmake() { make ${makeFlags} O="$obj" HOSTLDFLAGS="$HOSTLDFLAGS" -j"$NIX_BUILD_CORES" "$@"; }

      # Fails when Kconfig drops a value of a fragment.
      (cd ${source} && ARCH=arm64 CROSS_COMPILE=${cross.targetPrefix} devices/config jingpad-a1 "$obj")
      if grep -Fxv -f "$obj/.config" ${configfile}; then echo "the kernel has another value"; exit 1; fi
      # The initramfs has no modules. What it needs has to be built in.
      for sym in $(cat ${./built-in}); do
        grep -qx "CONFIG_$sym=y" "$obj/.config" || { echo "not built in: $sym"; exit 1; }
      done

      kmake Image ${dtb} modules
      # arm64 Image magic at byte 56: a build for the wrong machine stops here.
      test "$(dd if="$obj/arch/arm64/boot/Image" bs=1 skip=56 count=4 status=none)" = "$(printf 'ARM\x64')"
      kmake modules_install INSTALL_MOD_PATH="$out" INSTALL_MOD_STRIP=1 DEPMOD=true
      rm -f "$out/lib/modules/${modDirVersion}"/{source,build}
      depmod -b "$out" ${modDirVersion}
      mkdir -p "$out/dtbs/sprd"
      cp "$obj/arch/arm64/boot/Image" "$obj/System.map" "$out/"
      cp "$obj/arch/arm64/boot/dts/${dtb}" "$out/dtbs/sprd/"
      cp "$obj/.config" "$out/config"
      cp "$obj/Module.symvers" "$out/"

      # For modules: the objects are not needed, the generated files are.
      kmake modules_prepare
      find "$obj" \( -name '*.o' -o -name '*.a' -o -name '*.ko' -o -name '*.mod' -o -name '*.mod.c' \
        -o -name '.*.cmd' -o -name 'vmlinux*' ! -name '*.lds' \) -exec rm -rf {} +
      rm -rf "$obj/arch/arm64/boot"
      mkdir -p "$dev"
      cp -r "$obj" "$dev/build"
      ln -s ${source} "$dev/source"
    '';
    passthru = old.passthru or { } // {
      inherit
        configfile
        cross
        source
        dtb
        ;
      # One tree for every start. The rescue image of 7.3.6 has a smaller one.
      minimalDtb = dtb;
    };
  })
