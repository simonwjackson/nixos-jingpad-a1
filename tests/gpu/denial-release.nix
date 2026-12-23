# Denial for the virtual machine test: upstream's own x86_64 release programs
# (compositor, Flutter engine and shell), patched for NixOS. Nothing here goes
# on the tablet. Building the Flutter engine takes hours; these files do not.
#
# Upstream's server keeps the last few releases only. When the URLs stop
# working, take the next release: the files under compositor/kms and
# compositor/src/bin/deniald/startup.rs are what this test is about.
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
  # Another build of the same version's compositor.
  deniald ? null,
}:
let
  version = "0.7.7";
  fetch =
    file: hash:
    fetchurl {
      url = "https://packages.denialwm.org/arch/x86_64/${file}-1-x86_64.pkg.tar.zst";
      name = "${lib.replaceStrings [ "%3A" ] [ "-" ] file}.pkg.tar.zst";
      inherit hash;
    };
in
stdenvNoCC.mkDerivation {
  pname = "denial-release";
  inherit version;
  srcs = [
    (fetch "denial-${version}" "sha256-k6XJAE2/LwhcI5zjrlGmRRDEzw7FeKiB7so3OTXh6Tg=")
    (fetch "denial-flutter-engine-1%3A${version}" "sha256-BP8cVSqGAMUi02D0V/CyCV3Iw3OROl3AaCdk+wYKS8M=")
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
    # A user unit and D-Bus service per program; the test needs the target only.
    substituteInPlace $out/lib/systemd/user/*.service $out/share/dbus-1/services/*.service \
      --replace-fail /usr/bin $out/bin
    rm -r $out/lib/elogind $out/lib/systemd/system-sleep $out/lib/systemd/system
    runHook postInstall
  '';
  meta = {
    description = "Denial ${version} release programs for tests";
    homepage = "https://github.com/denialwm/denial";
    license = lib.licenses.gpl3Plus;
    platforms = [ "x86_64-linux" ];
    sourceProvenance = [ lib.sourceTypes.binaryNativeCode ];
  };
}
