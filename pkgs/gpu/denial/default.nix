# Denial for the tablet and for the virtual machine test: upstream's own release programs
# (Flutter engine, shell, apps), patched for NixOS, with a compositor from source that has
# our patch. Building the Flutter engine takes hours; these files do not.
#
# Upstream's server keeps the last few releases only. When the URLs stop working, take the
# next release for all of it, and look whether the patch still applies.
{
  lib,
  stdenvNoCC,
  stdenv,
  fetchurl,
  autoPatchelfHook,
  zstd,
  bash,
  fontconfig,
  libdrm,
  libgbm,
  libglvnd,
  libinput,
  libpulseaudio,
  libxkbcommon,
  pam,
  polkit,
  seatd,
  systemd,
  vulkan-loader,
  wayland,
  # The compositor. null: upstream's binary.
  deniald ? null,
}:
let
  version = "0.7.7";
  arch = stdenv.hostPlatform.parsed.cpu.name;
  fetch =
    file: hashes:
    fetchurl {
      url = "https://packages.denialwm.org/arch/${arch}/${file}-1-${arch}.pkg.tar.zst";
      name = "${lib.replaceStrings [ "%3A" ] [ "-" ] file}.pkg.tar.zst";
      hash = hashes.${arch};
    };
in
stdenvNoCC.mkDerivation {
  pname = "denial";
  inherit version;
  srcs = [
    (fetch "denial-${version}" {
      aarch64 = "sha256-nJyvOKXhV3JaTWVn2iTH5wJ1KdPkTfIwSCzt3xOspTk=";
      x86_64 = "sha256-k6XJAE2/LwhcI5zjrlGmRRDEzw7FeKiB7so3OTXh6Tg=";
    })
    (fetch "denial-flutter-engine-1%3A${version}" {
      aarch64 = "sha256-EFEXEQO5ViksHUE4fPo/B6COsjrfW5DrtsfDtUIbuKg=";
      x86_64 = "sha256-BP8cVSqGAMUi02D0V/CyCV3Iw3OROl3AaCdk+wYKS8M=";
    })
  ];
  nativeBuildInputs = [
    autoPatchelfHook
    zstd
  ];
  buildInputs = [
    bash
    stdenv.cc.cc.lib
    fontconfig
    libdrm
    libgbm
    libinput
    libxkbcommon
    polkit
    seatd
    systemd
  ];
  # Opened by name while running.
  runtimeDependencies = [
    libglvnd
    libpulseaudio
    pam
    vulkan-loader
    wayland
  ];
  dontUnpack = true;
  dontStrip = true;
  installPhase = ''
    runHook preInstall
    mkdir -p unpacked $out
    for archive in $srcs; do
      tar --zstd --force-local -xf "$archive" -C unpacked
    done
    cp -a unpacked/usr/. $out/
    cp -a unpacked/etc $out/etc
    ${lib.optionalString (deniald != null) "install -m755 ${deniald}/bin/deniald $out/bin/deniald"}
    substituteInPlace $out/lib/systemd/user/*.service $out/share/dbus-1/services/*.service \
      --replace-fail /usr/bin $out/bin
    rm -r $out/lib/elogind $out/lib/systemd/system-sleep $out/lib/systemd/system
    runHook postInstall
  '';
  meta = {
    description = "Denial ${version}: upstream's release, with a compositor for small display memory";
    homepage = "https://github.com/denialwm/denial";
    license = lib.licenses.gpl3Plus;
    platforms = [
      "aarch64-linux"
      "x86_64-linux"
    ];
    sourceProvenance = [ lib.sourceTypes.binaryNativeCode ];
  };
}
