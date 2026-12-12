{
  description = "NixHarbor — native Qt application store";

  # Immutable even without flake.lock; keep in step with the catalog when refreshed.
  inputs.nixpkgs.url = "github:NixOS/nixpkgs/f13cc2263db2091fb4650f8029eb334455cbde33";

  outputs = { self, nixpkgs }:
    let
      # The pinned Nixpkgs provides Darwin stdenv on Apple Silicon.
      systems = [ "x86_64-linux" "aarch64-linux" "aarch64-darwin" ];
      forAllSystems = nixpkgs.lib.genAttrs systems;
      version = nixpkgs.lib.removeSuffix "\n" (builtins.readFile ./VERSION);
    in {
      packages = forAllSystems (system:
        let pkgs = import nixpkgs { inherit system; };
        in rec {
          nixharbor = assert version == "0.1.0"; pkgs.stdenv.mkDerivation {
            pname = "nixharbor";
            inherit version;
            # Only runtime/build inputs enter the store; exclude keys and local data.
            src = pkgs.lib.fileset.toSource {
              root = ./.;
              fileset = pkgs.lib.fileset.unions [
                ./CMakeLists.txt ./VERSION ./src ./tests ./tools
                ./packaging/nixharbor.desktop
                ./packaging/io.github.keithxc.nixharbor.svg
                ./packaging/io.github.keithxc.nixharbor.metainfo.xml
                ./packaging/validate-desktop.py
                ./docs/screenshots/store-en.png
                ./docs/screenshots/store-zh_CN.png
                (pkgs.lib.fileset.fileFilter
                  (file: builtins.elem file.name [
                    "sample-catalog.json" "sample-catalog.sig" "sample-catalog.json.sig"
                    "schema.json" "recipe-revision.txt" "signing-public.pem"
                  ]) ./catalog)
                (if builtins.pathExists ./recipes then
                  pkgs.lib.fileset.fileFilter (file: file.hasExt "nix") ./recipes
                 else pkgs.lib.fileset.maybeMissing ./recipes)
              ];
            };
            nativeBuildInputs = [ pkgs.cmake pkgs.ninja pkgs.pkg-config pkgs.qt6.wrapQtAppsHook
              pkgs.python3
            ] ++ pkgs.lib.optionals pkgs.stdenv.hostPlatform.isLinux [
              pkgs.desktop-file-utils pkgs.appstream
            ];
            buildInputs = [ pkgs.qt6.qtbase pkgs.openssl pkgs.curl pkgs.icu pkgs.nlohmann_json ];
            nativeCheckInputs = [ pkgs.fontconfig pkgs.dejavu_fonts pkgs.noto-fonts-cjk-sans ];
            cmakeFlags = [ "-DBUILD_TESTING=ON" ];
            doCheck = true;
            # The Nix sandbox build directory is the complete test boundary. No
            # installs, downloads or host-profile operations form part of a build.
            preConfigure = ''
              export MYGIT_TESTS_DIR="$NIX_BUILD_TOP/nixharbor-tests"
              export MYGIT_EVIDENCE_DIR="$MYGIT_TESTS_DIR/evidence"
              mkdir -p "$MYGIT_TESTS_DIR" "$MYGIT_EVIDENCE_DIR"
            '';
            preCheck = ''
              export FONTCONFIG_FILE=${pkgs.makeFontsConf {
                fontDirectories = [ pkgs.dejavu_fonts pkgs.noto-fonts-cjk-sans ];
              }}
              export QT_QPA_PLATFORM=offscreen
            '';
            checkPhase = ''
              runHook preCheck
              python3 "$src/packaging/validate-desktop.py" --source-root "$src"
              ${pkgs.lib.optionalString pkgs.stdenv.hostPlatform.isLinux ''
                desktop-file-validate "$src/packaging/nixharbor.desktop"
                appstreamcli validate --no-net "$src/packaging/io.github.keithxc.nixharbor.metainfo.xml"
              ''}
              ctest --output-on-failure --parallel "''${NIX_BUILD_CORES:-1}"
              runHook postCheck
            '';
            postInstall = pkgs.lib.optionalString pkgs.stdenv.hostPlatform.isLinux ''
              python3 "$src/packaging/validate-desktop.py" --source-root "$src" --installed-prefix "$out"
              desktop-file-validate "$out/share/applications/nixharbor.desktop"
              appstreamcli validate-tree --no-net "$out"
            '';
            meta = {
              description = "Native desktop application store for Nix";
              mainProgram = "nixharbor";
              platforms = systems;
            };
          };
          default = nixharbor;
        });
      checks = forAllSystems (system: { inherit (self.packages.${system}) nixharbor; });
      devShells = forAllSystems (system:
        let pkgs = import nixpkgs { inherit system; };
        in { default = pkgs.mkShell { inputsFrom = [ self.packages.${system}.nixharbor ]; }; });
    };
}
