{
  description = "NixOS on the JingLing JingPad A1 (Unisoc UD710 / T7510)";

  inputs = {
    # Not simply the newest one: the compositor Denial and the vendor's graphics library
    # must share one glibc, libgbm and libglvnd (docs/graphics.md).
    nixpkgs.url = "github:NixOS/nixpkgs/4975466d324710c576dc11ad614684e6bd8cad8e";
  };

  outputs =
    { self, nixpkgs }:
    let
      inherit (nixpkgs) lib;
      # Everything builds and runs on x86_64-linux, except the programs of the tablet's
      # own system (aarch64-linux).
      pkgs = nixpkgs.legacyPackages.x86_64-linux;
      tabletPkgs = nixpkgs.legacyPackages.aarch64-linux;
      parts = import ./pkgs { pkgs = tabletPkgs; };
      mainline = parts.mainline { };
      variants = lib.genAttrs [ "audio" "ports" "sleep" ] (variant: parts.mainline { inherit variant; });
      tools = import ./tools { inherit pkgs; };
      example = self.nixosConfigurations.example;
      withModules = modules: example.extendModules { inherit modules; };
      systems = {
        inherit example;
        onPerpetua = withModules [ { hardware.jingpad-a1.kernel.source = "perpetua"; } ];
        optionsOther = withModules [ ./tests/options-other.nix ];
        audio = withModules [ { hardware.jingpad-a1.kernel.variant = "audio"; } ];
        ports = withModules [ { hardware.jingpad-a1.kernel.variant = "ports"; } ];
        sleep = withModules [ { hardware.jingpad-a1.kernel.variant = "sleep"; } ];
      };
      tests = import ./tests {
        inherit
          pkgs
          tabletPkgs
          parts
          tools
          systems
          ;
      };
    in
    {
      nixosModules.default = import ./modules;
      nixosModules.jingpad-a1 = self.nixosModules.default;

      # The module and nothing personal, not even an SSH key. So its root image does not
      # build (docs/contributing.md says how to build one of it).
      nixosConfigurations.example = lib.nixosSystem {
        modules = [
          self.nixosModules.default
          ./examples/configuration.nix
        ];
      };

      packages.x86_64-linux = {
        inherit (mainline) kernel initramfs;
        inherit (mainline.modules) pvrsrvkm jingpad-wcn;
        kernel-perpetua = parts.perpetua.kernel;
        pvrsrvkm-perpetua = parts.perpetua.modules.pvrsrvkm;
        jingpad-wcn-perpetua = parts.perpetua.modules.jingpad-wcn;
        # The first image on a tablet, for the partition recovery.
        rescue-image = mainline.rescue;
        rescue-image-perpetua = parts.perpetua.rescue;
        inherit (variants.audio.modules) jingpad-audio;
        inherit (variants.sleep.modules) jingpad-wcn-sleep;
      }
      // lib.mapAttrs' (name: set: lib.nameValuePair "kernel-${name}" set.kernel) variants
      // tools;

      # The programs of the graphics path run on the tablet (docs/graphics.md).
      packages.aarch64-linux = lib.filterAttrs (_: lib.isDerivation) (
        import ./pkgs/gpu { pkgs = tabletPkgs; }
      );

      # docs/contributing.md. .github/workflows/check.yml builds the light ones.
      checks.x86_64-linux = tests.light // tests.virtual // tests.graphics // tests.finished;
      checks.aarch64-linux = tests.tablet;
      light-checks = lib.attrNames tests.light;

      formatter.x86_64-linux = pkgs.nixfmt;
    };
}
