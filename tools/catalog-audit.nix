# Evaluate the same recipe and arguments used by Store::install. No build or root.
{ recipesDir, revision, appId, system, sha256, source, recipeType }:
let
  recipes = builtins.toPath recipesDir;
  pin = import (recipes + "/nixpkgs.nix") { inherit revision system; };
  policy = import (recipes + "/catalog-policy.nix");
  selected = policy.${appId};
  package = import (recipes + "/${recipeType}.nix") {
    inherit revision appId system sha256 source;
  };
  # Modern nixpkgs has simple, list and compound AND/OR license records.
  flatten = value:
    if builtins.isList value then pin.pkgs.lib.concatMap flatten value
    else if (value.licenseType or "simple") == "compound" then flatten value.licenses
    else [ value ];
  licenses = flatten package.meta.license;
in
assert builtins.hasAttr appId policy;
assert builtins.elem recipeType [ "nixpkgs-attr" "verified-deb-wrap" "verified-appimage-wrap" ];
assert recipeType != "nixpkgs-attr" || package.drvPath == pin.pkgs.${selected.attr}.drvPath;
{
  attribute = selected.attr;
  category = selected.category;
  recipePath = selected.path;
  mainProgram = package.meta.mainProgram;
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
