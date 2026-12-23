# GBM on Android's gralloc (gralloc.c), under the name of the GPU's kernel
# driver.
{
  stdenv,
  libdrm,
  libgbm,
  libhybris,
  android-headers,
}:
stdenv.mkDerivation {
  pname = "gbm-gralloc";
  # The backend ABI is libgbm's.
  inherit (libgbm) version;
  src = ./gralloc.c;
  dontUnpack = true;
  buildInputs = [
    libdrm
    libgbm
    libhybris
  ];
  # nodelete: the vendor libraries register exit handlers, and libgbm unloads
  # a backend with its last device.
  buildPhase = ''
    runHook preBuild
    $CC -std=gnu17 -O2 -Wall -Wextra -Werror -fPIC -shared -fvisibility=hidden \
      -I${libgbm.src}/src/gbm/main -isystem ${android-headers}/include/android-29 \
      -I${libdrm.dev}/include/libdrm \
      -o gralloc_gbm.so $src -lgralloc -Wl,-z,defs,-z,nodelete
    runHook postBuild
  '';
  installPhase = ''
    runHook preInstall
    install -Dm755 gralloc_gbm.so $out/lib/gbm/gralloc_gbm.so
    ln -s gralloc_gbm.so $out/lib/gbm/pvr_gbm.so
    runHook postInstall
  '';
  meta = {
    description = "GBM backend on Android's gralloc for the PowerVR render node";
    platforms = [ "aarch64-linux" ];
  };
}
