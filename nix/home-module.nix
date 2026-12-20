# Home Manager module for Aether. The flake wrapper sets
# `programs.aether.package`; the overlay also provides a default.
{ config, pkgs, lib, ... }:

let
  cfg = config.programs.aether;
in
{
  options.programs.aether = {
    enable = lib.mkEnableOption "Aether image viewer";

    package = lib.mkOption {
      type = lib.types.nullOr lib.types.package;
      default = pkgs.aether or null;
      description = "The Aether package to install.";
    };
  };

  config = lib.mkIf cfg.enable {
    assertions = [
      {
        assertion = cfg.package != null;
        message = "programs.aether.package must be set (enable the aether overlay or use the flake module)";
      }
    ];
    home.packages = lib.optional (cfg.package != null) cfg.package;
  };
}
