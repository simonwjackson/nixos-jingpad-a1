# Drivers of Linux itself, as modules for a finished kernel that was built without them.
# The kernel and everything that is tested with it stay as they are.
#
#   import ./in-tree.nix { inherit pkgs kernel; names = [ "net/sched/sch_fq" ]; options = [ "NET_SCH_FQ" ]; }
#
# `names` are the files without .ko, in the order in which they load. `options` are what
# turns them on; an option that starts with "!" stays off. The build fails when an option
# would change a part that is built into the kernel, because a struct could then differ.
# "NAME=y" is for a switch that belongs to one of these modules and to nothing else.
# The result has $out/lib/modules, for boot.extraModulePackages, and $out/in-order.
{
  pkgs,
  kernel,
  names,
  options,
}:
let
  inherit (pkgs) lib;
  wanted = map (
    option:
    if lib.hasPrefix "!" option then
      "# CONFIG_${lib.removePrefix "!" option} is not set"
    else
      "CONFIG_${option}${lib.optionalString (!lib.hasInfix "=" option) "=m"}"
  ) options;
in
pkgs.runCommand "jingpad-a1-in-tree-modules-${kernel.modDirVersion}"
  {
    nativeBuildInputs =
      kernel.nativeBuildInputs
      ++ (with pkgs; [
        elfutils
        openssl
        # For the build host. Not every kernel lists it.
        stdenv.cc
      ]);
    buildInputs = kernel.buildInputs;
    wanted = lib.concatLines wanted;
    passAsFile = [ "wanted" ];
  }
  ''
    cp -r ${kernel.dev}/build obj
    chmod -R u+w obj
    kmake() { make -C ${kernel.source} O="$PWD/obj" ARCH=arm64 CROSS_COMPILE=${kernel.cross.targetPrefix} -j"$NIX_BUILD_CORES" "$@"; }
    # What the finished kernel has stays as it is.
    while read -r line; do
      name=$(grep -oE 'CONFIG_[A-Z0-9_]+' <<< "$line")
      grep -q "^$name=" ${kernel}/config || echo "$line" >> obj/.config
    done < "$wantedPath"
    kmake -s olddefconfig
    # A struct that changed would not fit the finished kernel.
    own=$(grep -h '=y$' "$wantedPath" || echo none)
    diff <(grep -v '=m$' obj/.config | grep ^CONFIG | grep -vxF "$own") <(grep -v '=m$' ${kernel}/config | grep ^CONFIG)
    kmake -s modules_prepare
    # The kernel exports what these need. There are no symbol versions to compare.
    kmake KBUILD_MODPOST_WARN=1 ${toString (map (name: "${name}.ko") names)}
    extra=$out/lib/modules/${kernel.modDirVersion}/extra
    mkdir -p $extra $out/in-order
    n=10
    for name in ${toString names}; do
      cp obj/$name.ko $extra/
      ln -s $extra/''${name##*/}.ko $out/in-order/$n-''${name##*/}.ko
      n=$((n + 1))
    done
  ''
