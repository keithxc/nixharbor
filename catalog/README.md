# Signed catalogs and offline maintenance

`sample-catalog.json` is an exact-byte UTF-8 catalog with a detached, raw
64-byte Ed25519 signature in `sample-catalog.json.sig`. JSON whitespace and LF
endings are part of the signed payload. The runtime trust anchor is compiled into
`src/core/catalog_internal.h`; `signing-public.pem` is a human-readable copy.

Catalog v4 uses the same trust anchor as v3. Twelve applications have entries for
both `x86_64-linux` and `aarch64-linux`. WeChat's length and SHA-256 cover each
complete vendor deb. The other eleven entries measure the bytes of a specific
package expression in the locked Nixpkgs tree. Nix verifies the package closure
during realization.

The v4 additions are Firefox, LibreOffice, VSCodium, OBS Studio, Audacity and
Thunderbird. Their application IDs, categories and recipe paths are listed in
[the recipe policy](../recipes/catalog-policy.nix). Each global and CN recipe URL
returned bytes identical to the pinned source on the mm4 connection on
2026-12-12. The audit on pk4 checked all 24 derivations, including version,
platform availability, main program and license IDs. See the
[Chinese provenance notes](README.zh-CN.md) for the scope of the measurements.

## Build

The C++20 executable `nixharbor-catalog-tool` links the same strict catalog
validator as the runtime, OpenSSL Crypto and nlohmann/json. It does not require
Qt. Use the workspace resolver before building or generating test material:

```sh
build_paths=$(python3 ../tools/build-paths.py --project nixharbor --task sprint-dec12-w11 --platform macos-arm64 --shell --create) || exit 1
eval "$build_paths"
cmake -S . -B "$MYGIT_WORK_DIR/catalog-tool.noindex" -DNIXHARBOR_BUILD_UI=OFF
cmake --build "$MYGIT_WORK_DIR/catalog-tool.noindex" --target nixharbor-catalog-tool test_catalog_tool
ctest --test-dir "$MYGIT_WORK_DIR/catalog-tool.noindex" -R '^test_catalog_tool$' --output-on-failure
tool="$MYGIT_WORK_DIR/catalog-tool.noindex/nixharbor-catalog-tool"
```

Resolve the actual host's platform when running elsewhere. Dependencies must be
available through the toolchain or `CMAKE_PREFIX_PATH` as for the main project.

## Verify an exact-byte signed catalog

```sh
"$tool" verify --catalog catalog/sample-catalog.json \
  --signature catalog/sample-catalog.json.sig --now 2026-12-12T12:00:00Z
```

Without `--public-key`, verification uses the compiled trust anchor. For local
test fixtures add `--public-key /absolute/path/to/test-public.pem`. The tool
authenticates the signature before parsing JSON, then applies the runtime's
strict fields, duplicate-key, date, expiry, pinned revision, architecture and
reviewed-source rules. It returns JSON containing catalog version, app count,
SHA-256 and the trust mode. No accepted-version state is read or advanced.
Verification here does not prove a catalog is newer than a user's accepted
catalog; the application's persistent rollback/equivocation checks still apply.

## Generate local test keys and sign

```sh
mkdir -p "$MYGIT_TESTS_DIR/catalog-tool-keys"
chmod 700 "$MYGIT_TESTS_DIR/catalog-tool-keys"
keys="$MYGIT_TESTS_DIR/catalog-tool-keys"
"$tool" keygen --local-test --private-key "$keys/private.pem" --public-key "$keys/public.pem"
"$tool" sign --catalog catalog/sample-catalog.json --private-key "$keys/private.pem" \
  --output "$keys/test-catalog.sig" --now 2026-12-12T12:00:00Z
"$tool" verify --catalog catalog/sample-catalog.json --signature "$keys/test-catalog.sig" \
  --public-key "$keys/public.pem" --now 2026-12-12T12:00:00Z
```

Key generation requires `--local-test`. It does not rotate or install a runtime
trust anchor. A locally signed catalog fails verification against embedded
trust. `sign` first validates the input and then signs its original bytes;
it never reformats JSON. For identical input and key the signature is deterministic.
Encrypted PEM keys are rejected without an interactive password prompt.

All output files are created exclusively; existing files, symlinks and missing
or symlinked parent directories are rejected. The caller creates output
directories first. Private keys must stay outside Git repositories in a
user-owned 0700 directory; private key files must be user-owned 0600 files with
one hard link. Key contents are never printed. Keep them out of logs, evidence,
packages and commits. Each output is fsynced. Two key files cannot be committed
as a filesystem transaction: if the second output fails after the first is
written, the first file is safely retained; inspect it before retrying with new
output names. The tool never overwrites or auto-deletes an existing key.

## Review unsigned candidates

```sh
"$tool" diff --old /absolute/path/to/old.json --new /absolute/path/to/candidate.json \
  --now 2026-12-12T12:00:00Z
```

Both candidates must pass strict content validation at the supplied time.
`diff` does not authenticate signatures; its JSON explicitly says
`"authenticated": false`. It emits deterministic RFC 6902 operations using
app IDs and artifact architectures as object keys, plus both exact-byte hashes
and catalog versions. App/artifact array reordering produces no semantic change.
Alias and source-list ordering remains visible. Review changed versions, expiry,
sizes, hashes, sources, consent and distribution terms before signing.

All commands are offline and invoke no download, Nix, profile, installation or
publication operations. `--now` takes strict UTC `YYYY-MM-DDTHH:MM:SSZ`; omit it
to use the actual system clock. Fix it for reproducible historical verification
or review. This time override and external public key exist only in this tool;
the app continues to use its compiled key and real system clock. Exit code 0
means success, including a diff with changes; failures return 1 on stderr.
