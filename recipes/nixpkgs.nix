{ revision, system }:
assert revision == "f13cc2263db2091fb4650f8029eb334455cbde33";
assert builtins.elem system [ "x86_64-linux" "aarch64-linux" ];
let
  # With a fixed NAR hash, Nix can reuse a cached tree while GitHub is offline.
  tree = builtins.fetchTarball {
    name = "source";
    url = "https://github.com/NixOS/nixpkgs/archive/${revision}.tar.gz";
    sha256 = "sha256-MUOpxIfAgUwK21CCfOOVW5fUuVQZp0NF0aIqd5iCPYA=";
  };
in {
  inherit tree;
  pkgs = import tree { inherit system; config.allowUnfree = true; };
}
