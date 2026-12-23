# The kernel modules of the tablet, for one kernel (../kernel or ../kernel/perpetua).
# `pkgs` is an x86_64-linux package set; the modules are cross-compiled with the
# compiler of the kernel.
#
# A kernel gives, besides the usual attributes: `cross` (its compiler) and the output
# `dev` with `source` (the patched tree) and `build` (its generated files).
{ pkgs, kernel }:
let
  inherit (pkgs) lib;
  inherit (kernel) cross modDirVersion;
  prefix = cross.targetPrefix;
  # name = the file without .ko. build = shell code that makes module/NAME.ko, with
  # `kmake` for Kbuild in a writable copy of the kernel's build directory.
  mkModule =
    {
      name,
      build,
      check ? "",
      sleep ? false,
      nativeBuildInputs ? [ ],
      ...
    }@args:
    pkgs.stdenv.mkDerivation (
      builtins.removeAttrs args [
        "name"
        "build"
        "check"
        "sleep"
      ]
      // {
        pname = lib.replaceStrings [ "_" ] [ "-" ] name;
        version = modDirVersion;
        nativeBuildInputs = [
          cross
        ]
        ++ (with pkgs; [
          bc
          elfutils
          kmod
          openssl
          perl
          python3
        ])
        ++ nativeBuildInputs;
        dontConfigure = true;
        dontStrip = true;
        buildPhase = ''
          runHook preBuild
          cp -r ${kernel.dev}/build kout
          chmod -R u+w kout
          kmake() {
            make -C ${kernel.dev}/source O="$PWD/kout" ARCH=arm64 CROSS_COMPILE=${prefix} -j"$NIX_BUILD_CORES" "$@"
          }
          ${build}
          runHook postBuild
        '';
        # The build already fails at a symbol that the kernel does not have.
        installPhase = ''
          runHook preInstall
          info() { ${prefix}readelf -p .modinfo module/${name}.ko; }
          info | grep -q "vermagic=${modDirVersion} SMP preempt mod_unload aarch64"
          ${check}
          install -Dm644 module/${name}.ko "$out/lib/modules/${modDirVersion}/extra/${name}.ko"
          runHook postInstall
        '';
        meta = {
          license = lib.licenses.gpl2Only;
          platforms = [ "x86_64-linux" ];
        };
      }
    );
in
{
  pvrsrvkm = import ./pvrsrvkm {
    inherit
      pkgs
      mkModule
      cross
      kernel
      ;
  };
  jingpad-wcn = import ./jingpad-wcn { inherit mkModule; };
  # For kernel.variant = "sleep".
  jingpad-wcn-sleep = import ./jingpad-wcn {
    inherit mkModule;
    sleep = true;
  };
  # For kernel.variant = "audio".
  jingpad-audio = import ./jingpad-audio { inherit mkModule cross; };
}
