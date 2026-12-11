# The signed artifact is the package expression, never executable catalog code.
{ revision, appId, system, sha256, source }:
let
  inherit (import ./nixpkgs.nix { inherit revision system; }) tree pkgs;
  attrs = { vlc = "vlc"; wechat = "wechat"; qq = "qq";
            gimp = "gimp"; inkscape = "inkscape"; alacritty = "alacritty"; };
  package = pkgs.${attrs.${appId}};
  # These paths mirror the catalog's app-to-recipe allowlist at this revision.
  paths = {
    vlc = "pkgs/by-name/vl/vlc/package.nix";
    wechat = "pkgs/by-name/we/wechat/package.nix";
    qq = "pkgs/by-name/qq/qq/package.nix";
    gimp = "pkgs/applications/graphics/gimp/default.nix";
    inkscape = "pkgs/applications/graphics/inkscape/default.nix";
    alacritty = "pkgs/by-name/al/alacritty/package.nix";
  };
  recipe = tree + "/${paths.${appId}}";
  verifiedSource = builtins.path {
    path = /. + source; name = "audited-recipe"; inherit sha256; recursive = false;
  };
in
assert builtins.match "[0-9a-f]{40}" revision != null;
assert builtins.hashFile "sha256" recipe == sha256;
assert builtins.hashFile "sha256" verifiedSource == sha256;
package
