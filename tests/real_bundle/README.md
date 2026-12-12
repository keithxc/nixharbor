# Real production bundle migration acceptance

Opt-in Linux acceptance; never registered with CTest. Uses the unmodified embedded-key
signed catalog, production recipes, Store worker, Nix binary and bundle CLI. It installs
Alacritty and VLC in a fresh source profile, exports its actual installed set, plans and
restores that bundle in a separate clean profile, checks real executable versions and
private-DB GC roots, and repeats apply to prove no app/cache/root/desktop rewrite.

Build outside the source tree:

```sh
cmake -S "$source" -B "$build" -DCMAKE_BUILD_TYPE=Release \
  -DNIXHARBOR_BUILD_UI=OFF -DBUILD_TESTING=OFF -DNIXHARBOR_REAL_BUNDLE_ACCEPTANCE=ON
cmake --build "$build" --target nixharbor-cli nixharbor-real-bundle --parallel 2
```

Prepare a **fresh** direct child of the caller-owned `lane`. Seed its private local
store with the genuine full production Alacritty/VLC closures and the locked Nixpkgs
tree. The pinned tree is currently `/nix/store/5nkhmqz763hkvibmrjbwfapcvva1zmcx-source`.
As in Wave14, use explicit `nix copy --from daemon --to "local?root=$run/store-root"`
in an already isolated seeding environment; do not use the default store for writes.
The runner does not copy or download any closures itself.

```sh
bwrap --ro-bind / / --dev /dev --proc /proc --bind "$lane" "$lane" \
  --overlay-src /nix/store --overlay-src "$run/store-root/nix/store" \
  --ro-overlay /nix/store --chdir "$lane" -- \
  python3 -B "$source/tests/real_bundle/run.py" \
  --lane "$lane" --run-dir "$run" --driver "$build/nixharbor-real-bundle" \
  --cli "$build/nixharbor-cli" --nixpkgs-source "$locked_tree"
```

The run directory may initially contain only seeded `store-root`. Every HOME, XDG,
Nix configuration, temporary build and profile path is private; the two profiles
share only this private Nix database/store. The read-only canonical overlay must
expose private outputs. No host profile, Nix database or system configuration is
writable. Substituters and remote builders are disabled, so missing inputs fail.

This is deliberately offline: exact signed recipe bytes are copied from the pinned
private Nixpkgs tree into **both** independent download caches, after checking size,
SHA-256 and byte equality with the read-only canonical view. Production Store checks
them again and invokes real `nix build` with the original recipes. Preseeded genuine
outputs can be reused; this run proves production realization, root registration and
migration, and does not claim network transfer or compilation from scratch.

`transaction.json` is portable evidence with only allowlisted labels, app IDs, versions,
counts and digests. It contains no paths, mirror URLs, commands or raw errors.
`commands.log` is private diagnostic material. Both remain in the isolated run.
Catalog anti-rollback timestamp refreshes are expected; dry-run and repeated-apply
checks compare all other NixHarbor state/cache/desktop bytes and file identities.
