# run.py replaces the two @...@ JSON string literals. No nixpkgs fetch.
{ source, sha256, appId, system, ... }:
let
  bash = (builtins.storePath @BASH@) + "/bin/bash";
  coreutils = builtins.storePath @COREUTILS@;
  payload = /. + source;
  version = (builtins.fromJSON (builtins.readFile payload)).version;
  mk = name: script: derivation {
    inherit name system;
    builder = bash;
    args = [ "-eu" "-c" script ];
    preferLocalBuild = true;
    allowSubstitutes = false;
  };
  shared = mk "storage-fixture-shared" ''
    ${coreutils}/bin/mkdir -p "$out"
    printf '%s\n' '${bash}' '${coreutils}' > "$out/dependencies"
  '';
  leaf = mk ("storage-fixture-leaf-" + version) ''
    ${coreutils}/bin/mkdir -p "$out"
    printf '%s\n' '${shared}' '${version}' > "$out/version"
  '';
in
assert (appId == "vlc" || appId == "gimp") && (version == "one" || version == "two");
assert builtins.hashFile "sha256" payload == sha256;
mk ("storage-fixture-" + appId + "-" + version) ''
  ${coreutils}/bin/mkdir -p "$out/bin"
  printf '%s\n' '#!${bash}' \
    'echo "${appId}:${version}" > "$NH_LAUNCH_MARKER"' > "$out/bin/${appId}"
  ${coreutils}/bin/chmod +x "$out/bin/${appId}"
  ${coreutils}/bin/cp '${payload}' "$out/payload.json"
  printf '%s\n' '${shared}' '${leaf}' > "$out/references"
''
