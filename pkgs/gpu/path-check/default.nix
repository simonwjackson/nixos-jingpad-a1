# gpu-path-check: every step of the graphics path, one line each, without
# taking the screen.
{
  stdenv,
  libdrm,
  libgbm,
  libglvnd,
}:
stdenv.mkDerivation {
  name = "gpu-path-check";
  src = ./path-check.c;
  dontUnpack = true;
  buildInputs = [
    libdrm
    libgbm
    libglvnd
  ];
  buildPhase = ''
    runHook preBuild
    $CC -std=gnu17 -O2 -Wall -Wextra -Werror -I${libdrm.dev}/include/libdrm \
      -o gpu-path-check $src -lEGL -lGLESv2 -lgbm -ldrm
    runHook postBuild
  '';
  installPhase = ''
    runHook preInstall
    install -Dm755 -t $out/bin gpu-path-check
    runHook postInstall
  '';
  meta.mainProgram = "gpu-path-check";
}
