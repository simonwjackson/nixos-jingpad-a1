# libhybris' EGL and the gralloc GBM backend against stand-ins for Android's
# libhardware and the vendor's EGL. Runs on any arm64 machine: the stand-ins
# have no libc, so Android's own libraries are not needed.
{
  stdenv,
  gbmPackages,
  libdrm,
  libgbm,
  libglvnd,
}:
stdenv.mkDerivation {
  name = "vendor-egl-test";
  src = ./.;
  buildInputs = [
    libdrm
    libgbm
    libglvnd
  ];
  # The stand-ins are Android libraries: no libc, no stack protector.
  hardeningDisable = [ "all" ];
  buildPhase = ''
    runHook preBuild
    android() {
      $CC -std=gnu17 -O2 -Wall -Wextra -Werror -fPIC -ffreestanding -fno-builtin \
        -fvisibility=hidden -nostdlib -shared -Wl,-soname,"$1" -Wl,-z,defs \
        -isystem ${gbmPackages.android-headers}/include/android-29 -o "$1" "$2"
      patchelf --remove-rpath "$1"
    }
    android libhardware.so hardware.c
    android libEGL_vendor.so egl.c
    $CC -std=gnu17 -O2 -Wall -Wextra -Werror -I${libdrm.dev}/include/libdrm \
      -o vendor-egl vendor-egl.c -lEGL -lGLESv2 -lgbm
    runHook postBuild
  '';
  doCheck = true;
  checkPhase = ''
    runHook preCheck
    export HYBRIS_LD_LIBRARY_PATH=$PWD LIBEGL=$PWD/libEGL_vendor.so LIBGLESV2=$PWD/libEGL_vendor.so
    export GBM_BACKENDS_PATH=${gbmPackages.gbm-gralloc}/lib/gbm GBM_BACKEND=gralloc
    export __EGL_VENDOR_LIBRARY_FILENAMES=${gbmPackages.libhybris}/share/glvnd/egl_vendor.d/10_libhybris.json
    ./vendor-egl /dev/null | tee log
    grep -qx 'vendor-egl: PASS' log
    runHook postCheck
  '';
  # tests/gpu/vendor-libraries.sh uses this libhardware with the real EGL.
  installPhase = ''
    install -Dm644 log $out/log
    install -Dm644 -t $out/lib libhardware.so libEGL_vendor.so
  '';
  dontPatchELF = true;
}
