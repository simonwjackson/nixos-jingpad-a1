# Android 10 (API 29) headers for libhybris. Halium's repository skips API 29;
# UBports has it.
{
  lib,
  stdenvNoCC,
  fetchzip,
}:
stdenvNoCC.mkDerivation {
  pname = "android-headers";
  version = "10.0.0";
  src =
    let
      rev = "cc4f98f489a4294b1846031208dd113ceff4e364";
    in
    fetchzip {
      url = "https://gitlab.com/ubports/development/core/hybris-support/android-headers/-/archive/${rev}/android-headers-${rev}.tar.gz";
      hash = "sha256-iXdfgxaPm+4l6R6IWGnefDcJDRMD4FDCMUfCfKpq7n0=";
    };
  dontConfigure = true;
  dontBuild = true;
  installPhase = ''
    runHook preInstall
    mkdir -p $out/include/android-29 $out/lib/pkgconfig
    cp -r 29/. $out/include/android-29/
    substitute debian/android-headers-29.pc $out/lib/pkgconfig/android-headers.pc \
      --replace-fail prefix=/usr prefix=$out
    runHook postInstall
  '';
  meta = {
    description = "Android 10 headers";
    license = lib.licenses.asl20;
  };
}
