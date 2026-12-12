#!/usr/bin/env python3
"""Opt-in Linux bundle CLI migration against production catalog, recipes and Nix."""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import time

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("real_storage_guard", HERE.parent / "real_storage/run.py")
guard = importlib.util.module_from_spec(spec)
spec.loader.exec_module(guard)
check, plain_absolute = guard.check, guard.plain_absolute
APPS = {"alacritty": "pkgs/by-name/al/alacritty/package.nix", "vlc": "pkgs/by-name/vl/vlc/package.nix"}


def arguments():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lane", required=True)
    parser.add_argument("--run-dir", required=True)
    parser.add_argument("--driver", required=True)
    parser.add_argument("--cli", required=True, help="Native production nixharbor-cli binary")
    parser.add_argument("--nixpkgs-source", required=True, help="Seeded canonical locked /nix/store/...-source")
    return parser.parse_args()


def digest(data):
    return hashlib.sha256(data).hexdigest()


def members(session):
    result = []
    for item in Path("/proc").iterdir():
        if item.name.isdigit():
            try:
                fields = (item / "stat").read_text().rsplit(")", 1)[1].split()
                if int(fields[3]) == session and fields[0] != "Z":
                    result.append(int(item.name))
            except (OSError, ValueError, IndexError):
                pass
    return result


def command(root, env, evidence, label, argv, timeout=600):
    # Full command/error text remains only in private logs, never portable evidence.
    start = time.monotonic()
    with (root / "commands.log").open("ab") as log:
        log.write(("\n[" + label + "]\n").encode())
        log.flush()
        process = subprocess.Popen(list(map(str, argv)), cwd=root, env=env, stdin=subprocess.DEVNULL,
                                   stdout=subprocess.PIPE, stderr=log, start_new_session=True)
        forced = False
        try:
            output, _ = process.communicate(timeout=timeout)
        except subprocess.TimeoutExpired:
            forced = True
            output = b""
        finally:
            # Production workers spawn process groups within this owned session.
            remaining = members(process.pid)
            if remaining:
                forced = True
                for pid in remaining:
                    try:
                        os.kill(pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
                process.wait(timeout=15)
            if process.stdout:
                process.stdout.close()
        log.write(output)
        log.flush()
        pending = members(process.pid)
        evidence["commands"].append({"step": label, "exit_code": process.returncode,
                                     "forced": forced, "remaining_children": len(pending),
                                     "stdout_sha256": digest(output),
                                     "elapsed_ms": round((time.monotonic() - start) * 1000)})
        check(process.returncode == 0 and not forced and not pending, "Command failed: " + label)
        return output


def profile_environment(root, name):
    profile = root / name
    profile.mkdir(mode=0o700)
    env = guard.isolated_environment(profile)
    env["NIX_REMOTE"] = "local?root=" + str(root / "store-root")
    env["NH_REAL_BUNDLE_RUN"] = str(root)
    env["NIX_USER_PROFILE_DIR"] = str(profile / "profiles")
    (profile / "profiles").mkdir(mode=0o700)
    return env


def snapshot(profile):
    # Both content and metadata must remain unchanged after a repeated apply.
    result = {}
    for leaf in ("data/NixHarbor/NixHarbor", "cache/NixHarbor/NixHarbor", "data/applications"):
        for path in sorted((profile / leaf).rglob("*")):
            relative = str(path.relative_to(profile))
            # Catalog authentication advances its anti-rollback clock on every load.
            if relative == "data/NixHarbor/NixHarbor/catalog-state.json":
                continue
            stat = path.lstat()
            if path.is_symlink():
                result[relative] = ["link", os.readlink(path), stat.st_mtime_ns, stat.st_ino]
            elif path.is_file():
                result[relative] = ["file", digest(path.read_bytes()), stat.st_mtime_ns, stat.st_ino]
    return result


def run_scenarios(args, root, evidence):
    source_env = profile_environment(root, "source")
    restore_env = profile_environment(root, "restore")
    preserved = {
        root / "source/home/Documents/source-only.txt": b"source-private-document\n",
        root / "source/config/alacritty/alacritty.toml": b"# source personal settings\n",
        root / "restore/home/Documents/existing.txt": b"destination-private-document\n",
        root / "restore/config/alacritty/alacritty.toml": b"# destination personal settings\n",
    }
    for path, data in preserved.items():
        guard.write_private(path, data)
    nix = next((p for p in ("/run/current-system/sw/bin/nix", "/nix/var/nix/profiles/default/bin/nix")
                if os.access(p, os.X_OK)), "")
    check(nix, "Nix is missing at production discovery paths")
    nix_store = str(Path(nix).with_name("nix-store"))
    check(os.access(nix_store, os.X_OK), "Independent nix-store query unavailable")
    def run(label, argv, env=source_env, timeout=600):
        return command(root, env, evidence, label, argv, timeout)
    info = json.loads(run("private-store-info", [nix, "store", "info", "--json"]))
    expected_url = "local?root=" + str(root / "store-root")
    check(info.get("url") in (expected_url, expected_url.replace("local?", "local://?", 1)), "Wrong Nix store")
    private_store = root / "store-root/nix/store"
    source_path = plain_absolute(args.nixpkgs_source)
    check(source_path.parent == Path("/nix/store") and guard.STORE_NAME.fullmatch(source_path.name), "Invalid input path")
    run("private-input-registration", [nix, "path-info", "--json", source_path])
    physical_source = private_store / source_path.name
    check(physical_source.is_dir() and not physical_source.is_symlink(), "Input not in private store")
    harness = root / "harness"
    (harness / "bin").mkdir(parents=True, mode=0o700)
    resources = harness / "share/nixharbor"
    resources.mkdir(parents=True, mode=0o700)
    for name, executable in (("nixharbor-real-bundle", args.driver), ("nixharbor-cli", args.cli)):
        destination = harness / "bin" / name
        shutil.copyfile(executable, destination)
        destination.chmod(0o700)
    # Use exact production recipes and the embedded-key signed catalog. No rendered recipe.
    shutil.copytree(HERE.parent.parent / "recipes", resources / "recipes")
    (resources / "catalog").mkdir(mode=0o700)
    for name in ("sample-catalog.json", "sample-catalog.sig", "sample-catalog.json.sig", "recipe-revision.txt"):
        original = HERE.parent.parent / "catalog" / name
        if original.is_file():
            shutil.copyfile(original, resources / "catalog" / name)
    catalog_bytes = (resources / "catalog/sample-catalog.json").read_bytes()
    catalog = json.loads(catalog_bytes)
    expected_versions = {app["appId"]: app["version"] for app in catalog["apps"] if app["appId"] in APPS}
    check(set(expected_versions) == set(APPS), "Missing production catalog apps")
    arch = "aarch64-linux" if os.uname().machine == "aarch64" else "x86_64-linux"
    artifacts = {}
    for app in catalog["apps"]:
        app_id = app["appId"]
        if app_id not in APPS:
            continue
        artifact = next(a for a in app["artifacts"] if a["arch"] == arch)
        physical = physical_source / APPS[app_id]
        visible = source_path / APPS[app_id]
        check(physical.is_file() and not physical.is_symlink(), "Private recipe missing")
        data = physical.read_bytes()
        check(visible.read_bytes() == data, "Canonical input differs from private input")
        check(len(data) == artifact["size"] and digest(data) == artifact["sha256"], "Recipe differs from signed catalog")
        artifacts[app_id] = artifact
        # Offline cache priming, independently checked above and again by production Store.
        for profile in ("source", "restore"):
            cache = root / profile / "cache/NixHarbor/NixHarbor"
            cache.mkdir(mode=0o700, parents=True, exist_ok=True)
            guard.write_private(cache / (artifact["sha256"] + ".blob"), data)
    evidence.update(architecture=arch, catalog_sha256=digest(catalog_bytes), catalog_version=catalog["catalogVersion"],
                    artifact_delivery="offline-signed-cache", recipe_mode="unmodified-production",
                    expected_versions=expected_versions)
    driver = harness / "bin/nixharbor-real-bundle"
    cli = harness / "bin/nixharbor-cli"
    install_result = json.loads(run("source-install", [driver, root, "source", "install"]))
    check(install_result == {"installed": expected_versions, "previous": {}}, "Source versions differ")
    source_snapshot = snapshot(root / "source")
    bundle = root / "migration.json"
    run("export-bundle", [cli, "export-bundle", "--output", bundle, "--mirror", "global"])
    raw_bundle = bundle.read_bytes()
    portable = json.loads(raw_bundle)
    check(portable["app_ids"] == sorted(APPS), "Bundle must contain exactly source installed apps")
    for forbidden in (str(root).encode(), b"/nix/store/", b"http://", b"https://"):
        check(forbidden not in raw_bundle, "Bundle leaked paths or addresses")
    evidence["bundle_sha256"] = digest(raw_bundle)
    plan = json.loads(run("plan-clean-profile", [cli, "plan-restore", "--bundle", bundle], restore_env))
    items = plan["items"]
    check({i["app_id"] for i in items} == set(APPS) and all(i["status"] == "install" for i in items), "Clean plan is not all install")
    check(not (root / "restore/data/NixHarbor/NixHarbor/installed.json").exists() or
          not json.loads((root / "restore/data/NixHarbor/NixHarbor/installed.json").read_bytes())["apps"],
          "Restore profile was already installed")
    before_dry_run = snapshot(root / "restore")
    run("dry-run", [cli, "restore-bundle", "--bundle", bundle, "--dry-run"], restore_env)
    check(snapshot(root / "restore") == before_dry_run, "Dry run changed profile files")
    applied = json.loads(run("restore-apply", [cli, "restore-bundle", "--bundle", bundle, "--apply"], restore_env))
    check(applied.get("success") is True and applied.get("applied") is True and
          {r["app_id"]: r["outcome"] for r in applied["results"]} == {app: "installed" for app in APPS},
          "Apply did not report each app installed")
    evidence["first_apply"] = applied
    versions = json.loads(run("restored-versions", [driver, root, "restore", "versions"], restore_env))
    check(versions == install_result, "Restored versions differ from source")

    def verify_profile(name, env):
        ledger = json.loads((root / name / "data/NixHarbor/NixHarbor/installed.json").read_bytes())
        check(set(ledger["apps"]) == set(APPS), "Unexpected installed app")
        proof = {}
        for app_id, entry in sorted(ledger["apps"].items()):
            link = Path(entry["root"])
            check(link.parent == root / name / "data/NixHarbor/NixHarbor/roots" and link.is_symlink(), "Escaped GC root")
            target = Path(os.readlink(link))
            check(target.parent in (Path("/nix/store"), private_store) and guard.STORE_NAME.fullmatch(target.name), "Invalid root target")
            physical = private_store / target.name
            canonical = Path("/nix/store") / target.name
            check(physical.is_dir() and canonical.is_dir(), "Output missing from private or canonical store")
            data = json.loads(run(name + "-" + app_id + "-private-output", [nix, "path-info", "--json", canonical], env))
            rows = data.items() if isinstance(data, dict) else ((r["path"], r) for r in data)
            rows = dict(rows)
            check(str(canonical) in rows and isinstance(rows[str(canonical)].get("narSize"), int) and
                  rows[str(canonical)]["narSize"] > 0, "Private DB missing output or NAR size")
            closure = sorted(set(run(name + "-" + app_id + "-private-closure",
                                     [nix_store, "--query", "--requisites", canonical], env).decode().splitlines()))
            check(str(canonical) in closure and all(Path(p).parent == Path("/nix/store") and
                  guard.STORE_NAME.fullmatch(Path(p).name) and (private_store / Path(p).name).exists() and
                  Path(p).exists() for p in closure), "Output closure is absent from private store")
            roots = run(name + "-" + app_id + "-registered-root", [nix_store, "--query", "--roots", canonical], env).decode().splitlines()
            check(any(r == str(link) or r == str(link) + " -> " + str(target) or r == str(link) + " -> " + str(physical) or r == str(link) + " -> " + str(canonical) for r in roots), "GC root not registered in private DB")
            binary = link / "bin" / app_id
            check(binary.is_file() and os.access(binary, os.X_OK), "Real executable absent")
            version_bytes = run(name + "-" + app_id + "-executable-version", [binary, "--version"], env, timeout=25)
            check(expected_versions[app_id].encode() in version_bytes, "Executable version disagrees with catalog")
            proof[app_id] = {"version": entry["version"], "root_registered": True,
                             "output_id_sha256": digest(target.name.encode()),
                             "nar_bytes": rows[str(canonical)]["narSize"],
                             "closure_paths": len(closure),
                             "closure_sha256": digest("\n".join(closure).encode()),
                             "executable_version_sha256": digest(version_bytes),
                             "signed_payload_sha256": artifacts[app_id]["sha256"]}
        return proof
    evidence["source"] = verify_profile("source", source_env)
    evidence["restored"] = verify_profile("restore", restore_env)
    check(evidence["source"] == evidence["restored"], "Migration outputs differ")
    repeated_plan = json.loads(run("plan-repeat", [cli, "plan-restore", "--bundle", bundle], restore_env))
    check(all(i["status"] == "already_installed" for i in repeated_plan["items"]), "Repeat plan is not already-installed")
    before_repeat = snapshot(root / "restore")
    repeated = json.loads(run("repeat-apply", [cli, "restore-bundle", "--bundle", bundle, "--apply"], restore_env))
    check(repeated.get("success") is True and repeated.get("applied") is True and
          {r["app_id"]: (r["outcome"], r.get("status")) for r in repeated["results"]} ==
          {app: ("skipped", "already_installed") for app in APPS}, "Repeat apply did not report skips")
    evidence["repeat_apply"] = repeated
    check(snapshot(root / "restore") == before_repeat, "Repeat apply changed files, roots or cache")
    check(snapshot(root / "source") == source_snapshot, "Migration changed the source profile")
    check(bundle.read_bytes() == raw_bundle, "Migration changed the bundle")
    for path, data in preserved.items():
        check(path.read_bytes() == data, "Personal file changed")
    check(not (root / "restore/home/Documents/source-only.txt").exists(), "Personal source document migrated")
    evidence.update(result="PASS", dry_run_unchanged=True, repeat_unchanged=True, source_unchanged=True,
                    personal_data_preserved=True)


def main():
    args = arguments()
    check(sys.platform == "linux", "Real bundle acceptance requires Linux")
    lane, root = plain_absolute(args.lane), plain_absolute(args.run_dir)
    check(lane.is_dir() and root.parent == lane and lane.stat().st_uid == os.geteuid(), "Invalid caller-owned lane")
    for executable in (args.driver, args.cli):
        check(Path(executable).is_absolute() and os.access(executable, os.X_OK), "Absolute native binaries required")
    if root.exists():
        check(root.is_dir() and root.stat().st_uid == os.geteuid() and {p.name for p in root.iterdir()} <= {"store-root"}, "Refusing reused run")
    else:
        root.mkdir(mode=0o700)
    for leaf in ("store-root", "store-root/nix/store", "store-root/nix/var/nix/db", "store-root/nix/var/log/nix",
                 "store-root/nix/var/nix/gcroots", "store-root/nix/var/nix/profiles", "store-root/nix/var/nix/temproots"):
        plain_absolute(str(root / leaf))
    os.umask(0o077)
    guard.write_private(root / ".real-bundle-owner", str(root).encode())
    evidence = {"schema_version": 1, "suite": "real-bundle-migration", "commands": []}
    try:
        run_scenarios(args, root, evidence)
    except BaseException:
        evidence.update(result="FAIL", failure="See private commands.log for the failed named step")
        raise
    finally:
        portable_evidence = json.dumps(evidence, indent=2) + "\n"
        check(all(secret not in portable_evidence for secret in (str(root), "/nix/store/", "https://", "http://")),
              "Transaction evidence contains private paths or URLs")
        (root / "transaction.json").write_text(portable_evidence)
    print("PASS: production CLI bundle migration; private transaction.json written")


if __name__ == "__main__":
    main()
