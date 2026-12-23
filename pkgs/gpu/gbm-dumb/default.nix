# GBM on KMS dumb buffers (dumb.c), installed under the names of the kernel
# drivers it serves: libgbm loads "<driver>_gbm.so".
{
  stdenv,
  libdrm,
  libgbm,
  # The JingPad's display is "sprd", with the mainline and the vendor kernel.
  # The virtual machine tests add "vkms".
  drivers ? [ "sprd" ],
}:
stdenv.mkDerivation {
  pname = "gbm-dumb";
  # The backend ABI is libgbm's.
  inherit (libgbm) version;
  src = ./dumb.c;
  dontUnpack = true;
  buildInputs = [
    libdrm
    libgbm
  ];
  buildPhase = ''
    runHook preBuild
    $CC -std=gnu17 -O2 -Wall -Wextra -Werror -fPIC -shared -fvisibility=hidden \
      -I${libgbm.src}/src/gbm/main -I${libdrm.dev}/include/libdrm \
      -o dumb_gbm.so $src -ldrm -pthread -Wl,-z,defs
    runHook postBuild
  '';
  installPhase = ''
    runHook preInstall
    install -Dm755 dumb_gbm.so $out/lib/gbm/dumb_gbm.so
    for driver in ${toString drivers}; do
      ln -s dumb_gbm.so $out/lib/gbm/"$driver"_gbm.so
    done
    runHook postInstall
  '';
  meta = {
    description = "GBM backend for display controllers with KMS dumb buffers only";
    platforms = [
      "aarch64-linux"
      "x86_64-linux"
    ];
  };
}
