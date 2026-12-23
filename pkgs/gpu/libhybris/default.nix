# libhybris: loads the tablet's Android (bionic) GPU libraries into glibc
# programs. Built as an EGL vendor for GLVND, so programs link the usual
# libEGL and libGLESv2.
{
  lib,
  stdenv,
  fetchFromGitHub,
  autoreconfHook,
  pkg-config,
  python3,
  libglvnd,
  wayland,
  wayland-scanner,
  android-headers,
}:
stdenv.mkDerivation {
  pname = "libhybris-glvnd";
  version = "0.1.0-unstable-2026-06-24";
  src = fetchFromGitHub {
    owner = "libhybris";
    repo = "libhybris";
    rev = "7079712a42ea2754adf747e70c6cc75764c8596e";
    hash = "sha256-4SWFmjwDY1f4H0ZzuCeCLwK4+JqjBWrlo12/7rucwLA=";
  };
  sourceRoot = "source/hybris";
  patchFlags = [ "-p2" ];
  # What each one is for is in its header.
  patches = [
    ./patches/file-properties.patch
    ./patches/windowless-displays.patch
    ./patches/egl-1.5-functions.patch
    ./patches/bionic-thread-block.patch
    ./patches/bare-vendor-egl.patch
    ./patches/gralloc-on-demand.patch
  ];
  # The camera, audio, Wi-Fi and Vulkan parts and the tests stay out.
  postPatch = ''
    sed -i '/^SUBDIRS/,/^MAINTAINERCLEANFILES/{/^MAINTAINERCLEANFILES/!d}' Makefile.am
    sed -i '1i SUBDIRS = include common properties hardware ui gralloc libsync platforms egl glesv1 glesv2\n' Makefile.am
  '';
  nativeBuildInputs = [
    autoreconfHook
    pkg-config
    python3
    wayland-scanner
  ];
  buildInputs = [
    libglvnd
    wayland
    android-headers
  ];
  # API 29 (Android 10) headers select the linker "q".
  configureFlags = [
    "--enable-arch=arm64"
    "--enable-glvnd"
    "--enable-wayland"
    "--enable-property-cache"
    "--with-android-headers=${android-headers}/include/android-29"
    "--with-default-egl-platform=null"
    "--with-default-hybris-ld-library-path=/vendor/lib64:/system/lib64:/odm/lib64:/apex/com.android.runtime/lib64:/apex/com.android.runtime/lib64/bionic"
  ];
  enableParallelBuilding = true;
  # GLVND would look for the bare name in its own directories.
  postInstall = ''
    substituteInPlace $out/share/glvnd/egl_vendor.d/10_libhybris.json \
      --replace-fail '"libEGL_libhybris.so.0"' "\"$out/lib/libEGL_libhybris.so.0\""
  '';
  meta = {
    description = "Runs Android GPU drivers in glibc programs, as an EGL vendor for GLVND";
    homepage = "https://github.com/libhybris/libhybris";
    # Most files are Apache 2.0, Android's linker and C library parts are BSD, the EGL
    # headers MIT, and the Wayland platform LGPL 2.1.
    license = with lib.licenses; [
      asl20
      bsd2
      bsd3
      lgpl21Only
      mit
    ];
    platforms = [ "aarch64-linux" ];
  };
}
