{ inputs, stdenv }:

import ../mk-hyprland-plugin.nix { inherit inputs stdenv; } {
  pname = "transient-placement";
  version = "0.4.1";
  src = ./.;
  description = "Pre-layout sizing and centering for declared and configured Hyprland transients";
  doCheck = true;
}
