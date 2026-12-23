# Small programs that the graphics tests run.
{
  stdenv,
  libdrm,
  libgbm,
}:
let
  program =
    name: source: libraries:
    stdenv.mkDerivation {
      inherit name;
      dontUnpack = true;
      buildInputs = [
        libdrm
        libgbm
      ];
      buildPhase = ''
        $CC -std=gnu17 -O2 -Wall -Wextra -Werror -I${libdrm.dev}/include/libdrm \
          -o ${name} ${source} ${libraries}
      '';
      installPhase = "install -Dm755 -t $out/bin ${name}";
    };
in
{
  gbm-contract = program "gbm-contract" ./gbm-contract.c "-lgbm -ldrm";
  kms-shot = program "kms-shot" ./kms-shot.c "-ldrm";
  old-kernel = program "old-kernel" ./old-kernel.c "";
  limit-dumb = stdenv.mkDerivation {
    name = "limit-dumb";
    dontUnpack = true;
    buildInputs = [ libdrm ];
    buildPhase = ''
      $CC -std=gnu17 -O2 -Wall -Wextra -Werror -fPIC -shared -I${libdrm.dev}/include/libdrm \
        -o limit-dumb.so ${./limit-dumb.c}
    '';
    installPhase = "install -Dm755 -t $out/lib limit-dumb.so";
  };
}
