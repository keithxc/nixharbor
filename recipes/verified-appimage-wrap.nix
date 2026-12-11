{ revision, appId, system, sha256, source }:
let
  inherit (import ./nixpkgs.nix { inherit revision system; }) pkgs;
  src = builtins.path {
    path = /. + source; name = "vendor.AppImage"; inherit sha256; recursive = false;
  };
in
assert builtins.match "[0-9a-f]{40}" revision != null;
assert builtins.elem appId [ "wechat" "qq" ];
assert builtins.elem system [ "x86_64-linux" "aarch64-linux" ];
pkgs.appimageTools.wrapType2 {
  pname = "nixharbor-${appId}";
  version = "audited";
  inherit src;
  extraPkgs = p: [ p.fcitx5 p.glib p.nss p.alsa-lib ];
  extraInstallCommands = ''
    mv "$out/bin/nixharbor-${appId}" "$out/bin/${appId}"
  '';
}
