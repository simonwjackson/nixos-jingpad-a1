# The sound card, for the kernel variant "audio" (./README.md).
{ mkModule, cross }:
mkModule {
  name = "jingpad_audio";
  src = ./src;
  build = ''
    mkdir module
    cp *.[ch] Kbuild module/
    kmake M="$PWD/module" W=1 KCFLAGS=-Werror modules
  '';
  # Nothing may remove it while the DSP runs.
  check = ''
    ! ${cross.targetPrefix}nm module/jingpad_audio.ko | grep -qw cleanup_module
  '';
}
