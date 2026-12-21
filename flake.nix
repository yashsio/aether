{
  description = "Aether - minimal, fast Wayland-native image viewer";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs =
    { self, nixpkgs }:
    let
      inherit (nixpkgs.lib) genAttrs getExe;

      systems = [
        "x86_64-linux"
        "aarch64-linux"
      ];

      forEachSystem =
        perSystem:
        genAttrs systems (
          system:
          perSystem {
            pkgs = nixpkgs.legacyPackages.${system};
            inherit system;
          }
        );
    in
    {
      overlays.default = final: prev: {
        aether = final.callPackage ./nix/package.nix { };
      };

      packages = forEachSystem (
        { pkgs, ... }:
        rec {
          default = pkgs.callPackage ./nix/package.nix { };
          aether = default;
          # Self-contained musl binary for the release tarball: core viewer
          # with the built-in codecs and WebP, CPU renderer only.
          static = pkgs.pkgsStatic.callPackage ./nix/package.nix {
            withGL = false;
            withCodecs = false;
          };
        }
      );

      apps = forEachSystem (
        { system, ... }:
        {
          default = {
            type = "app";
            program = getExe self.packages.${system}.default;
          };
        }
      );

      devShells = forEachSystem (
        { pkgs, ... }:
        {
          default = pkgs.callPackage ./nix/devshell.nix { inherit pkgs; };
        }
      );

      nixosModules.default =
        { pkgs, lib, ... }:
        {
          imports = [ ./nix/nixos-module.nix ];
          programs.aether.package =
            lib.mkDefault self.packages.${pkgs.stdenv.hostPlatform.system}.default;
        };

      homeModules.default =
        { pkgs, lib, ... }:
        {
          imports = [ ./nix/home-module.nix ];
          programs.aether.package =
            lib.mkDefault self.packages.${pkgs.stdenv.hostPlatform.system}.default;
        };
    };
}
