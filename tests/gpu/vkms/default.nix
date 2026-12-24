# The kernel's own virtual display, with options for the traits of the JingPad's vendor
# driver (vendor-display.patch). Without options it is the same as the kernel's.
{
  lib,
  stdenv,
  kernel,
}:
stdenv.mkDerivation {
  pname = "vkms-vendor-display";
  inherit (kernel) version src;
  # Only this driver out of the kernel's source.
  unpackPhase = ''
    tar -xf $src --wildcards --strip-components=5 '*/drivers/gpu/drm/vkms/*'
  '';
  patches = [ ./vendor-display.patch ];
  hardeningDisable = [ "pic" ];
  nativeBuildInputs = kernel.moduleBuildDependencies;
  buildPhase = ''
    make -C ${kernel.dev}/lib/modules/${kernel.modDirVersion}/build M=$PWD CONFIG_DRM_VKMS=m modules
  '';
  installPhase = ''
    install -Dm444 -t $out/lib/modules/${kernel.modDirVersion}/updates vkms.ko
  '';
  meta.license = lib.licenses.gpl2Plus;
}
