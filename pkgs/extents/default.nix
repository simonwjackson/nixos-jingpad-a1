# jingpad-extents: where the root file lies on the storage (../../docs/storage.md).
# Static, because the initramfs has it.
{ stdenv, linuxHeaders }:
stdenv.mkDerivation {
  pname = "jingpad-extents";
  version = "1";
  src = ./jingpad-extents.c;
  dontUnpack = true;
  buildInputs = [ linuxHeaders ];
  buildPhase = "$CC -O2 -Wall -Wextra -Werror -o jingpad-extents $src";
  installPhase = "install -Dm755 jingpad-extents $out/bin/jingpad-extents";
  meta.mainProgram = "jingpad-extents";
}
