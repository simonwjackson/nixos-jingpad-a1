# libion.so on the kernel's dma-buf heaps, for the vendor's gralloc on a
# mainline kernel (ion.c). Put it first in HYBRIS_LD_LIBRARY_PATH. The vendor
# kernel has /dev/ion and no dma-buf heaps: leave it out there.
{ stdenv }:
stdenv.mkDerivation {
  pname = "ion-on-dma-heaps";
  version = "1";
  src = ./ion.c;
  dontUnpack = true;
  # The library has no libc under it: no stack protector, no fortify.
  hardeningDisable = [ "all" ];
  buildPhase = ''
    runHook preBuild
    $CC -std=c11 -O2 -Wall -Wextra -Werror -fPIC -ffreestanding -fno-builtin \
      -fno-stack-protector -fvisibility=hidden -nostdlib -shared \
      -Wl,-soname,libion.so -Wl,-z,defs -Wl,-z,noexecstack -Wl,--hash-style=both \
      -o libion.so $src
    patchelf --remove-rpath libion.so
    runHook postBuild
  '';
  dontPatchELF = true;
  doCheck = true;
  # Android's linker loads it: nothing to resolve, no search path, and the
  # three functions that the vendor's gralloc imports.
  checkPhase = ''
    runHook preCheck
    $READELF -d libion.so > dynamic
    grep -q 'Library soname: \[libion.so\]' dynamic
    ! grep -Eq 'NEEDED|TEXTREL|RUNPATH|RPATH' dynamic
    test -z "$($NM -D --undefined-only libion.so)"
    test "$($NM -D --defined-only libion.so | awk '$2 == "T" {print $3}' | sort | tr '\n' ' ')" = \
      'ion_alloc_fd ion_close ion_open '
    runHook postCheck
  '';
  installPhase = ''
    runHook preInstall
    install -Dm444 -t $out/lib libion.so
    runHook postInstall
  '';
  meta = {
    description = "Android's libion on the dma-buf heaps of mainline Linux";
    platforms = [ "aarch64-linux" ];
  };
}
