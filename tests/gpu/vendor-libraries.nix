# The arm64 build with the tablet's own libraries, on any arm64 machine and
# without the GPU: does Android's linker load them all, does the vendor's EGL
# answer, and does it end in an orderly way when it finds no GPU?
#
#   vendor-libraries DIRECTORY [RENDER_NODE]
#
# DIRECTORY has the files of pkgs/gpu/files/android-files.sha256. Any driver's render
# node will do.
#
# The files are not ours to publish. Take them from your own tablet.
{
  writeShellApplication,
  stdenv,
  coreutils,
  bubblewrap,
  gpu,
}:
let
  load-android = stdenv.mkDerivation {
    name = "load-android";
    dontUnpack = true;
    buildInputs = [ gpu.libhybris ];
    buildPhase = ''
      $CC -std=gnu17 -O2 -Wall -Wextra -Werror -o load-android ${./load-android.c} -lhybris-common
    '';
    installPhase = "install -Dm755 -t $out/bin load-android";
  };
in
writeShellApplication {
  name = "vendor-libraries";
  runtimeInputs = [
    bubblewrap
    coreutils
  ];
  text = ''
    files=$(realpath "$1")
    node=''${2:-/dev/dri/renderD128}
    (cd "$files" && sha256sum --check --quiet ${../../pkgs/gpu/files/android-files.sha256})
    echo "ok      $(wc -l < ${../../pkgs/gpu/files/android-files.sha256}) files with the known hashes"
    # As modules/gpu.nix lays it out, with only these files: whatever else a
    # library wants is missing here.
    tablet() {
      bwrap --ro-bind /nix /nix --dev-bind /dev /dev --proc /proc --ro-bind /sys /sys \
        --ro-bind /etc /etc --tmpfs /tmp --dir /run \
        --ro-bind "$files" "$files" \
        --dir /system --symlink "$files/system/lib64" /system/lib64 \
        --symlink ${gpu.android-config}/build.prop /system/build.prop \
        --dir /vendor/etc --symlink "$files/vendor/lib64" /vendor/lib64 \
        --symlink ${gpu.android-config}/powervr.ini /vendor/etc/powervr.ini \
        --setenv GBM_BACKEND gralloc \
        ${gpu.run}/bin/jingpad-gpu-run --force "$@"
    }
    libraries=()
    while read -r _ file; do libraries+=("/$file"); done < ${../../pkgs/gpu/files/android-files.sha256}
    tablet ${load-android}/bin/load-android "''${libraries[@]}"
    tablet ${gpu.path-check}/bin/gpu-path-check --no-gpu /dev/null "$node"
  '';
}
