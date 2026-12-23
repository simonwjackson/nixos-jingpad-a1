# The kernel driver of the PowerVR GPU: Imagination's DDK 1.11, which Unisoc published
# under GPL and MIT, from UBports, with the patches that Linux 7.3 needs. It starts the
# firmware that is on the tablet, and it needs the vendor's closed graphics library in
# user space (../../../docs/graphics.md). Mesa has no driver for this GPU.
{
  pkgs,
  mkModule,
  cross,
  kernel,
}:
let
  prefix = cross.targetPrefix;
in
mkModule {
  name = "pvrsrvkm";
  src = pkgs.fetchgit {
    url = "https://gitlab.com/ubports/porting/community-ports/android10/jingpad-a1/bsp_module_gpu_jing.git";
    # Branch W21.24.3.
    rev = "d6d857c82924ad8d8d2e6e76c51db1b2be8cc2c7";
    hash = "sha256-Lfm0P0gxtcggRqwtLcqpfZ/sCXDo4nraQdX7WwJgtZU=";
  };
  nativeBuildInputs = [ pkgs.which ];
  patches = map (name: ./patches + "/${name}") (
    builtins.filter (pkgs.lib.hasSuffix ".patch") (builtins.attrNames (builtins.readDir ./patches))
  );
  patchFlags = [
    "-p1"
    "--fuzz=0"
  ];
  build = ''
    # No finished objects in the source.
    if find rogue -type f \( -name '*.o' -o -name '*.a' -o -name '*.ko' -o -name '*_shipped' \
        -o -name '*.so' -o -name '*.bin' -o -name 'rgx.fw*' \) | grep .; then exit 1; fi
    patchShebangs rogue
    export KERNELDIR=$(readlink -f ${kernel.dev}/source) KBUILD_OUTPUT=$PWD/kout OUT=$PWD/gpuout
    # As the vendor's build/linux/roc1_android/Makefile. KERNEL_PATH picks the code for
    # sync files and dma fences.
    export BSP_BOARD_NAME=roc1_android TARGET_ARCH=arm64 BSP_BOARD_ARCH=arm64
    export PLATFORM_RELEASE=10 PLATFORM_VERSION=10
    export PVRSRV_NEED_PVR_DPF=1 KERNEL_PATH=kernel4.14 PVRSRV_APPHINT_HWRDEBUGDUMPLIMIT=4
    # Named by the DDK, but only a build of its user space fills them.
    mkdir -p "$OUT/include" "$OUT/target_neutral/intermediates/firmware" module
    # PVR_LDM_PLATFORM_PRE_REGISTERED: bind only the GPU of the device tree, and do not
    # invent a device.
    make -C rogue/driver/build/linux/roc1_android -f Makefile.rogue \
      CC=${prefix}gcc BUILD=release RGX_NOHW=0 BOARD_NAME=roc1 PVR_LDM_PLATFORM_PRE_REGISTERED=1 \
      PLATFORM_RELEASE=10 PLATFORM_VERSION=10 ARCH=arm64 CROSS_COMPILE=${prefix} \
      HOST_CC=gcc HOST_CXX=g++ -j"$NIX_BUILD_CORES" kbuild > ddk.log 2>&1 || { tail -40 ddk.log; exit 1; }
    cp "$OUT/target_aarch64/pvrsrvkm.ko" module/
  '';
  check = ''
    ${prefix}nm -u module/pvrsrvkm.ko > undefined
    # The module must not register a device of its own.
    ! grep -qw platform_device_register_full undefined
    info | grep -q 'alias=of:N\*T\*Csprd,rogue'
    # Without a parameter the GPU stays at its lowest clock, 384 MHz.
    info | grep -q 'parmtype=dvfs_governor:string'
    info | grep -q 'parmtype=dvfs_max_index:int'
    grep -qw dev_pm_opp_disable undefined
  '';
}
