# The signed artifact is the package expression, never executable catalog code.
{ revision, appId, system, sha256, source }:
let
  inherit (import ./nixpkgs.nix { inherit revision system; }) tree pkgs;
  policy = import ./catalog-policy.nix;
  selected = policy.${appId};
  package = pkgs.${selected.attr};
  recipe = tree + "/${selected.path}";
  verifiedSource = builtins.path {
    path = /. + source; name = "audited-recipe"; inherit sha256; recursive = false;
  };
in
assert builtins.match "[0-9a-f]{40}" revision != null;
assert builtins.hasAttr appId policy;
assert builtins.elem system [ "x86_64-linux" "aarch64-linux" ];
assert builtins.hashFile "sha256" recipe == sha256;
assert builtins.hashFile "sha256" verifiedSource == sha256;
package
