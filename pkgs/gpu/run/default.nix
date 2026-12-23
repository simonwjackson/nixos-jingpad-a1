# jingpad-gpu-run: a program with the environment of the graphics path.
{
  lib,
  writeShellApplication,
  coreutils,
  symlinkJoin,
  gbm-dumb,
  gbm-gralloc,
  libhybris,
  ion-on-dma-heaps,
}:
writeShellApplication {
  name = "jingpad-gpu-run";
  runtimeInputs = [ coreutils ];
  # The caller's PATH stays behind these.
  inheritPath = true;
  text =
    lib.replaceStrings
      [
        "@gbm@"
        "@eglVendor@"
        "@ion@"
      ]
      [
        "${symlinkJoin {
          name = "jingpad-gbm-backends";
          paths = [
            gbm-dumb
            gbm-gralloc
          ];
        }}"
        "${libhybris}/share/glvnd/egl_vendor.d/10_libhybris.json"
        "${ion-on-dma-heaps}"
      ]
      (builtins.readFile ./jingpad-gpu-run.sh);
  meta.description = "Run a compositor with the JingPad's GPU and display memory";
}
