# Linux 7.3.6 for the JingPad A1: the release, the patches in this directory, the
# device trees in dts/ and the configuration in config/ (../../docs/kernel.md).
#
# `pkgs` is an x86_64-linux package set. The kernel is cross-compiled with GCC, as the
# one that ran on the tablet. Every driver is built in, so the only modules are the
# ones in ../modules.
#
# variant = null, or one of the directories in variants/: a kernel with one more part,
# for tests. Each ran on the tablet alone, so there is no way to combine them.
{
  pkgs,
  variant ? null,
}:
let
  inherit (pkgs) lib;
  version = "7.3.6";
  cross = pkgs.pkgsCross.aarch64-multiplatform.stdenv.cc;
  extra = if variant == null then null else ./variants + "/${variant}";
  # In the order of their numbers.
  patchesIn =
    dir:
    map (name: dir + "/${name}") (
      lib.filter (lib.hasSuffix ".patch") (lib.attrNames (builtins.readDir dir))
    );

  # The whole patched tree, for the kernel, for its configuration and for modules.
  source =
    pkgs.runCommand "linux-${version}-jingpad-a1-source"
      {
        src = pkgs.fetchurl {
          url = "https://cdn.kernel.org/pub/linux/kernel/v7.x/linux-${version}.tar.xz";
          hash = "sha256-gYPUdadqD6/6ktbNUAr0IfWJ39AwCg8QYLuHXhHUVyM=";
        };
        nativeBuildInputs = with pkgs; [
          bash
          perl
          python3
        ];
        patches = patchesIn ./patches ++ lib.optionals (extra != null) (patchesIn extra);
      }
      ''
        mkdir $out
        tar -xf $src -C $out --strip-components=1
        cd $out
        for p in $patches; do
          echo "''${p##*/}"
          patch -p1 --fuzz=0 --no-backup-if-mismatch --batch --silent < "$p"
        done
        dts=arch/arm64/boot/dts/sprd
        cp ${./dts}/* $dts/
        ${lib.optionalString (
          extra != null
        ) "chmod u+w $dts/ud710-jingpad-a1.dts; cat ${extra}/board.dts >> $dts/ud710-jingpad-a1.dts"}
        echo 'dtb-$(CONFIG_ARCH_SPRD) += ud710-jingpad-a1.dtb ud710-jingpad-a1-minimal.dtb' >> $dts/Makefile
        patchShebangs scripts
      '';

  nativeBuildInputs = with pkgs; [
    cross
    # For the programs that Kbuild runs itself.
    stdenv.cc
    bc
    bison
    flex
    kmod
    openssl
    perl
    pkg-config
    python3
    rsync
  ];
  buildInputs = with pkgs; [
    elfutils
    openssl
    zlib
  ];
  # Kbuild runs these on the build host.
  hostFlags = ''export HOSTLDFLAGS="-Wl,-rpath,${lib.getLib pkgs.openssl}/lib -Wl,-rpath,${lib.getLib pkgs.elfutils}/lib"'';
  makeFlags = "-C ${source} ARCH=arm64 CROSS_COMPILE=${cross.targetPrefix}";

  fragments = [
    ./config/tablet.config
    ./config/nixos.config
  ]
  ++ lib.optional (extra != null && lib.pathExists (extra + "/kernel.config")) (
    extra + "/kernel.config"
  );

  # arm64's defconfig without its modules, then the fragments. A fragment that Kconfig
  # does not take in full stops the build. U-Boot copies the kernel as it is, without
  # unpacking, so it has to fit into a partition: every other platform goes out.
  mkConfig =
    {
      fragments,
      allPlatforms ? false,
    }:
    let
      files = lib.concatMapStringsSep " " (file: "${file}") fragments;
    in
    pkgs.runCommand "jingpad-a1-${version}.config" { inherit nativeBuildInputs buildInputs; } ''
      ${hostFlags}
      mkdir obj
      kmake() { make ${makeFlags} O="$PWD/obj" HOSTLDFLAGS="$HOSTLDFLAGS" -s "$@"; }
      kmake defconfig
      kmake mod2noconfig
      ${lib.optionalString (!allPlatforms) ''
        sed -nE 's/^(menu)?config (ARCH_[A-Z0-9_]+)$/\2/p' ${source}/arch/arm64/Kconfig.platforms |
          grep -vx ARCH_SPRD | sed 's/.*/# CONFIG_& is not set/' >> obj/.config
      ''}
      cat ${files} >> obj/.config
      # Kconfig takes the last value of a symbol.
      kmake olddefconfig 2> warnings || { cat warnings; exit 1; }
      cat ${files} |
        sed -n 's/^# \(CONFIG_[A-Za-z0-9_]*\) is not set$/\1=n/p; /^CONFIG_/p' |
        awk -F= '{ last[$1] = $0 } END { for (k in last) print last[k] }' |
        while IFS='=' read -r k v; do
          if [ "$v" = n ]; then
            ! grep -q "^$k=" obj/.config || echo "$k is not n"
          else
            grep -Fxq "$k=$v" obj/.config || echo "$k is not $v"
          fi
        done > dropped
      if [ -s dropped ]; then cat dropped; exit 1; fi
      if grep '=m$' obj/.config; then echo "a driver is a module"; exit 1; fi
      cp obj/.config $out
    '';
  config = mkConfig { inherit fragments; };

  # What NixOS modules read about the configuration, so that an evaluation builds no
  # kernel. The build compares it with the real one.
  facts = {
    CONFIG_MODULES = "y";
    CONFIG_SECURITY_LANDLOCK = "y";
    CONFIG_IP_NF_MATCH_RPFILTER = "y";
    CONFIG_LSM = ''"landlock,yama,bpf"'';
    CONFIG_ARCH_MMAP_RND_BITS_MAX = "33";
    CONFIG_ARCH_MMAP_RND_COMPAT_BITS_MAX = "16";
  };
  configfile = builtins.toFile "jingpad-a1-facts.config" (
    lib.concatStrings (lib.mapAttrsToList (name: value: "${name}=${value}\n") facts)
  );
in
(pkgs.linuxManualConfig {
  inherit version configfile;
  modDirVersion = version;
  src = source;
  config = lib.mapAttrs (_: lib.replaceStrings [ "\"" ] [ "" ]) facts;
  # The build host. The output is arm64.
  extraMeta.platforms = [ "x86_64-linux" ];
}).overrideAttrs
  (old: {
    pname = "linux-jingpad-a1" + lib.optionalString (variant != null) "-${variant}";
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
      if grep -Fxv -f ${config} ${configfile}; then echo "the kernel has another value"; exit 1; fi
      mkdir obj
      install -m644 ${config} obj/.config
      kmake() { make ${makeFlags} O="$PWD/obj" HOSTLDFLAGS="$HOSTLDFLAGS" -j"$NIX_BUILD_CORES" "$@"; }
      kmake Image modules
      # One at a time: two of them at once can break each other.
      make ${makeFlags} O="$PWD/obj" sprd/ud710-jingpad-a1.dtb sprd/ud710-jingpad-a1-minimal.dtb
      # arm64 Image magic at byte 56: a build for the wrong machine stops here.
      test "$(dd if=obj/arch/arm64/boot/Image bs=1 skip=56 count=4 status=none)" = "$(printf 'ARM\x64')"
      kmake modules_install INSTALL_MOD_PATH="$out" DEPMOD=true
      rm -f "$out/lib/modules/${version}"/{source,build}
      depmod -b "$out" ${version}
      mkdir -p "$out/dtbs/sprd"
      cp obj/arch/arm64/boot/Image obj/System.map "$out/"
      cp obj/arch/arm64/boot/dts/sprd/ud710-jingpad-a1*.dtb "$out/dtbs/sprd/"
      cp obj/.config "$out/config"
      cp obj/Module.symvers "$out/"

      # For modules: the objects are not needed, the generated files are.
      kmake modules_prepare
      find obj -name '*.o' -o -name '*.a' -o -name '.*.cmd' -o -name 'vmlinux*' ! -name '*.lds' | xargs rm -rf
      rm -rf obj/arch/arm64/boot
      mkdir -p "$dev"
      cp -r obj "$dev/build"
      ln -s ${source} "$dev/source"
    '';
    passthru = old.passthru or { } // {
      inherit
        configfile
        cross
        source
        variant
        mkConfig
        ;
      kernelConfig = config;
      # The configuration of the kernel that ran on the tablet, to compare with it.
      provenConfig = mkConfig {
        fragments = [ ./config/tablet.config ];
        allPlatforms = true;
      };
      dtb = "sprd/ud710-jingpad-a1.dtb";
      minimalDtb = "sprd/ud710-jingpad-a1-minimal.dtb";
    };
  })
