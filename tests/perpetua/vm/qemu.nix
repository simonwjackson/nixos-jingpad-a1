# QEMU with the machine "jingpad" (./jingpad.c) and nothing else that takes time
# to build.
{ pkgs }:
(pkgs.qemu.override {
  hostCpuTargets = [ "aarch64-softmmu" ];
  minimal = true;
}).overrideAttrs
  (old: {
    pname = "qemu-jingpad";
    postPatch = (old.postPatch or "") + ''
      cp ${./jingpad.c} hw/arm/jingpad.c
      cat >> hw/arm/Kconfig <<'EOF'

      config JINGPAD
          bool
          default y
          depends on TCG && AARCH64
          select ARM_GIC
      EOF
      substituteInPlace hw/arm/meson.build --replace-fail \
        "arm_common_ss.add(files('boot.c'))" \
        "arm_common_ss.add(when: 'CONFIG_JINGPAD', if_true: files('jingpad.c'))
      arm_common_ss.add(files('boot.c'))"
    '';
    doCheck = false;
    doInstallCheck = false;
  })
