# The device trees without a kernel build: only the headers come out of the kernel's
# archive. Two trees that ran on the tablet are here as text, and every difference to
# them needs a reason (kernel/*-differences.txt).
{ pkgs, kernel }:
let
  inherit (pkgs) lib;
  build =
    variant:
    pkgs.runCommand "jingpad-a1-device-trees${lib.optionalString (variant != null) "-${variant}"}"
      {
        nativeBuildInputs = with pkgs; [
          dtc
          gitMinimal
          stdenv.cc
        ];
      }
      ''
        tar -xf ${kernel.source.src} --strip-components=1 --wildcards \
          '*/include/dt-bindings' '*/include/uapi/linux/input-event-codes.h' '*/scripts/dtc/include-prefixes'
        git apply --include='include/*' ${../pkgs/kernel/patches/0002-clk-sprd-ud710.patch}
        cp ${../pkgs/kernel/dts}/* .
        ${lib.optionalString (variant != null) ''
          chmod +w *.dts
          cat ${../pkgs/kernel/variants + "/${variant}"}/board.dts >> ud710-jingpad-a1.dts
        ''}
        mkdir -p $out/dtbs/sprd
        for board in *.dts; do
          cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp -I. -Iinclude \
            -Iscripts/dtc/include-prefixes "$board" |
            dtc -q -I dts -O dtb -o "$out/dtbs/sprd/''${board%.dts}.dtb" -
        done
      '';
  trees = build null;
  # Enough of a kernel for pkgs/boot-image: the header that U-Boot and Linux read.
  fakeKernel =
    (pkgs.runCommand "jingpad-a1-fake-kernel" { nativeBuildInputs = [ pkgs.python3 ]; } ''
      cp -r ${trees} $out
      chmod -R u+w $out
      python3 -c '
      import struct, sys
      head = struct.pack("<IIQQQ24xI4x", 0x91005a4d, 0, 0, 0x1a00000, 10, 0x644d5241)
      open(sys.argv[1], "wb").write(head + bytes(1 << 20))' $out/Image
    '').overrideAttrs
      { passthru = { inherit (kernel) dtb minimalDtb; }; };
in
{
  inherit trees fakeKernel;
  device-trees =
    pkgs.runCommand "check-device-trees"
      {
        nativeBuildInputs = with pkgs; [
          dtc
          python3
        ];
      }
      ''
        compare() {
          dtc -q -I dts -O dtb ${./kernel/reference}/$1.dts > $1.dtb
          python3 ${./kernel/compare-dtb.py} $1.dtb ${trees}/dtbs/sprd/$2.dtb ${./kernel}/$1-differences.txt
        }
        compare daily ud710-jingpad-a1 | tee $out
        compare cold ud710-jingpad-a1-minimal | tee -a $out
        # The variants change only what they say, and never a voltage.
        for tree in ${
          toString (
            map (variant: "${build variant}/dtbs/sprd/ud710-jingpad-a1.dtb") [
              "audio"
              "ports"
              "sleep"
            ]
          )
        }; do
          fdtget $tree /soc/gpu@60000000 compatible > /dev/null
          fdtget $tree /__symbols__ ddr_dfs > /dev/null
        done
      '';
}
