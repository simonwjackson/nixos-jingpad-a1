# jingpad-swipe: a finger that moves Denial's shell, the same way each time.
{ stdenv }:
stdenv.mkDerivation {
  name = "jingpad-swipe";
  dontUnpack = true;
  buildPhase = "$CC -std=gnu17 -O2 -Wall -Wextra -Werror -o jingpad-swipe ${./swipe.c} -lm";
  installPhase = "install -Dm755 -t $out/bin jingpad-swipe";
  meta.mainProgram = "jingpad-swipe";
}
