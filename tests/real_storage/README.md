# Real Linux storage acceptance

This opt-in runner exercises the production Store API, HTTP downloads, Nix builds,
GC roots, launches and cleanup. It is not registered with CTest.
Use Linux with Nix, bubblewrap overlay support and native build dependencies.
Set absolute `source`, `build` and caller-owned isolated `lane` directories;
`run` must be a fresh direct child of `lane`, with no symlink boundaries.

```sh
cmake -S "$source" -B "$build" -DCMAKE_BUILD_TYPE=Release \
  -DNIXHARBOR_BUILD_UI=OFF -DBUILD_TESTING=OFF -DNIXHARBOR_REAL_STORAGE_ACCEPTANCE=ON
cmake --build "$build" --target nixharbor-real-storage --parallel 2
# bash/coreutils are pinned canonical /nix/store/<hash>-name package roots.
# seed is an offline nix-store --export archive containing their complete Linux closures.
mkdir -m 700 "$run"
NIX_REMOTE="local?root=$run/store-root" nix-store --import < "$seed"
bwrap --ro-bind / / --dev /dev --proc /proc --bind "$lane" "$lane" \
  --overlay-src /nix/store --overlay-src "$run/store-root/nix/store" \
  --ro-overlay /nix/store --chdir "$lane" -- \
  python3 "$source/tests/real_storage/run.py" \
  --lane "$lane" --run-dir "$run" --driver "$build/nixharbor-real-storage" \
  --bash "$bash" --coreutils "$coreutils"
```

Before starting, the run directory may contain only the seeded `store-root`.
The merged read-only canonical store must expose new private outputs for Store
checks and launches; only the supplied lane is writable. Keep networking available
for the loopback fixture server. Nix is discovered at the production NixOS/default
profile paths; its sibling `nix-store` is used for independent root queries.
The runner clears inherited overrides, isolates HOME/XDG/config/temp directories,
checks the effective private store URL, and disables substitutes and remote builds.

PASS proves exact cache/root/manifest byte counts, closure union/difference counts,
protection of active transfers and app locks, idempotent cleanup, working launches
and preserved user files. Canonical or physical out-links must match the private DB;
private fixture payloads must exist and match the canonical view byte for byte.
`result.json` retains API results, independent queries, file hashes and shutdown
proof; logs, rendered recipes and the private store remain for inspection.
Use a new run directory each time. No profile changes or garbage collection occur.
