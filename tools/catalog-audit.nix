# Evaluate the same recipe and arguments used by Store::install. No build or root.
{ recipesDir, revision, appId, system, sha256, source, recipeType }:
let
  recipes = builtins.toPath recipesDir;
  pin = import (recipes + "/nixpkgs.nix") { inherit revision system; };
  package = import (recipes + "/${recipeType}.nix") {
    inherit revision appId system sha256 source;
  };
  licenses = pin.pkgs.lib.toList package.meta.license;
in
assert builtins.elem appId [ "vlc" "wechat" "qq" "gimp" "inkscape" "alacritty" ];
assert recipeType != "nixpkgs-attr" || package.drvPath == pin.pkgs.${appId}.drvPath;
{
  derivation = package.drvPath;
  output = package.outPath;
  inherit (package) version system;
  supported = pin.pkgs.lib.meta.availableOn pin.pkgs.stdenv.hostPlatform package;
  licenses = map (license: {
    id = license.spdxId or license.shortName;
    free = license.free or true;
  }) licenses;
  # For vendor wrappers force the actual derivation source, not only passthru.
  source = if recipeType == "verified-deb-wrap" then {
    path = toString package.drvAttrs.src;
    # Hash inside the evaluator: local?root stores may have no host-visible
    # file at the logical /nix/store path returned above.
    sha256 = builtins.hashFile "sha256" package.drvAttrs.src;
    passthruMatches = toString package.src == toString package.drvAttrs.src;
  } else null;
}
