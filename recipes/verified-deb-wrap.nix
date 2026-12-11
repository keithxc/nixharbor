# The catalog supplies verified bytes, never a build expression or a command.
{ revision, appId, system, sha256, source }:
let
  inherit (import ./nixpkgs.nix { inherit revision system; }) pkgs;
  src = builtins.path {
    path = /. + source; name = "vendor.deb"; inherit sha256; recursive = false;
  };
in
assert builtins.elem appId [ "wechat" "qq" ];
assert builtins.elem system [ "x86_64-linux" "aarch64-linux" ];
# Import for the requested host architecture. Preserve upstream unpack hooks,
# patchelf/runtime libraries, IME/Wayland launchers, desktop files and icons.
pkgs.${appId}.overrideAttrs (old: {
  inherit src;
  # QQ also exposes src through passthru; keep that public attribute consistent
  # so callers never see (or realise) the upstream network fetcher instead.
  passthru = old.passthru // { inherit src; };
})
