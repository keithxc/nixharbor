#!/usr/bin/env python3
"""Explicit, offline, real Linux acceptance; never called by CTest."""
import argparse
import fcntl
import hashlib
import http.server
import json
import os
from pathlib import Path
import queue
import re
import signal
import shutil
import subprocess
import sys
import threading
import time
import urllib.parse

HERE = Path(__file__).resolve().parent
PREFIX = "NH_REAL_STORAGE_JSON="
PAYLOAD_NAME = re.compile(r"[0-9a-f]{64}\.(blob|part)\Z")
STORE_NAME = re.compile(r"[0123456789abcdfghijklmnpqrsvwxyz]{32}-[A-Za-z0-9+._?=-]+\Z")


def check(ok, message):
    if not ok:
        raise RuntimeError(message)


def plain_absolute(value):
    path = Path(value)
    check(path.is_absolute() and path == Path(os.path.normpath(value)), "Use normalized absolute paths")
    for parent in (path, *path.parents):
        check(not parent.is_symlink(), f"Symlink boundary refused: {parent}")
    # The store URL is deliberately not allowed to contain URI syntax.
    check(not any(c in value for c in "?&#%\n\r\0"), "Unsafe path for local store URI")
    return path


def arguments():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--lane", required=True, help="Existing isolated output directory owned by the caller")
    p.add_argument("--run-dir", required=True, help="Fresh direct child; may contain only seeded store-root")
    p.add_argument("--driver", required=True, help="Native Release nixharbor-real-storage binary")
    p.add_argument("--bash", required=True, help="Pinned /nix/store/<hash>-bash package root, already seeded")
    p.add_argument("--coreutils", required=True, help="Pinned /nix/store/<hash>-coreutils package root, already seeded")
    return p.parse_args()


def isolated_environment(root):
    # Do not inherit NIX_CONFIG, NIX_REMOTE, proxies, profiles, LD_PRELOAD, etc.
    env = {"PATH": "/run/current-system/sw/bin:/usr/bin:/bin", "LANG": "C", "LC_ALL": "C"}
    for key, leaf in {
        "HOME": "home", "XDG_CONFIG_HOME": "config", "XDG_CACHE_HOME": "cache",
        "XDG_DATA_HOME": "data", "XDG_STATE_HOME": "state", "XDG_RUNTIME_DIR": "runtime",
        "TMPDIR": "tmp", "NIX_CONF_DIR": "nix-conf",
    }.items():
        directory = root / leaf
        directory.mkdir(mode=0o700)
        env[key] = str(directory)
    env.update({
        "NIX_REMOTE": f"local?root={root}/store-root", "NIX_PATH": "", "NIX_PROFILES": "",
        "NIX_USER_CONF_FILES": str(root / "nix-conf/nix.conf"),
        "NH_REAL_STORAGE_RUN": str(root), "NH_LAUNCH_MARKER": str(root / "launch-marker"),
        "NIX_CONFIG": "\n".join([
            "experimental-features = nix-command flakes", "build-users-group =", "builders =",
            "substituters =", "trusted-substituters =", "sandbox = false", "fallback = false",
            "max-jobs = 1", "cores = 1", "auto-optimise-store = false", "min-free = 0", "max-free = 0",
            f"build-dir = {root}/builds", "accept-flake-config = false",
        ]),
    })
    (root / "builds").mkdir(mode=0o700)
    (root / "nix-conf/nix.conf").write_text("")
    return env


class Driver:
    def __init__(self, root, url, env, evidence):
        self.output = queue.Queue()
        self.log = (root / "driver.log").open("a", encoding="utf-8")
        self.proc = subprocess.Popen([str(root / "harness/bin/nixharbor-real-storage"), str(root), url],
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.log,
                                     text=True, bufsize=1, cwd=root, env=env, start_new_session=True)
        self.evidence = evidence
        self.closed = False
        self.thread = threading.Thread(target=self._read, daemon=True)
        self.thread.start()

    def _read(self):
        for line in self.proc.stdout:
            self.log.write(line)
            self.log.flush()
            if line.startswith(PREFIX):
                self.output.put(json.loads(line[len(PREFIX):]))
        self.output.put(None)

    def call(self, op, **kwargs):
        request = {"op": op, **kwargs}
        self.proc.stdin.write(json.dumps(request) + "\n")
        self.proc.stdin.flush()
        result = self.output.get(timeout=330)
        check(result is not None, f"Driver exited: see {self.log.name}")
        self.evidence.append({"request": request, "response": result})
        check(result.get("ok"), f"{op}: {result}")
        return {k: v for k, v in result.items() if k != "ok"}

    def close(self):
        if self.closed:
            return
        self.closed = True
        try:
            self.proc.stdin.close()  # Store destructor cancels and joins its workers.
        except BrokenPipeError:
            pass
        forced = False
        try:
            code = self.proc.wait(timeout=15)
        except subprocess.TimeoutExpired:
            forced = True
            # Production Nix/launcher children have separate process groups but
            # inherit this driver's owned session. Never kill by executable name.
            deadline = time.monotonic() + 2
            while time.monotonic() < deadline:
                members = self.session_members()
                if not members:
                    break
                for pid in members:
                    try:
                        os.kill(pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
                time.sleep(0.02)
            self.proc.wait()
            code = -1
        remaining = self.session_members()
        self.evidence.append({"shutdown": {"driverPid": self.proc.pid, "exitCode": code,
                                          "forced": forced, "remainingSessionPids": remaining}})
        self.thread.join(timeout=5)
        self.proc.stdout.close()
        self.log.close()
        check(code == 0 and not remaining, "Driver shutdown failed or owned child remains")

    def session_members(self):
        members = []
        for entry in Path("/proc").iterdir():
            if not entry.name.isdigit():
                continue
            try:
                # comm can contain spaces/parentheses; fields after its last ')'
                # begin with state, ppid, pgrp, session.
                fields = (entry / "stat").read_text().rsplit(")", 1)[1].split()
                if int(fields[3]) == self.proc.pid and fields[0] != "Z":
                    members.append(int(entry.name))
            except (OSError, ValueError, IndexError):
                pass
        return members


class PayloadServer(http.server.ThreadingHTTPServer):
    daemon_threads = True


def handler(payloads, entered, release):
    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_GET(self):
            version = urllib.parse.urlsplit(self.path).path.lstrip("/")
            if version not in payloads:
                self.send_error(404)
                return
            body = payloads[version]
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            if version == "two" and not release.is_set():
                self.wfile.write(body[:4096])
                self.wfile.flush()
                entered.set()
                if not release.wait(timeout=90):
                    return
                self.wfile.write(body[4096:])
            else:
                self.wfile.write(body)
    return Handler


def eventually(predicate, message, seconds=15):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if predicate():
            return
        time.sleep(0.02)
    raise RuntimeError(message)


def managed_cache(cache):
    return {p.name: p.lstat().st_size for p in cache.iterdir() if PAYLOAD_NAME.fullmatch(p.name)}


def write_private(path, data):
    path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    with path.open("xb") as f:
        f.write(data)
    path.chmod(0o600)


def run_scenarios(args, root, env, evidence):
    def cli(*argv):
        evidence["commands"].append(list(map(str, argv)))
        with (root / "nix.log").open("ab") as log:
            return subprocess.check_output(list(map(str, argv)), env=env, cwd=root,
                                           stdin=subprocess.DEVNULL, stderr=log, timeout=300).decode()

    expected_remote = f"local?root={root}/store-root"
    check(env["NIX_REMOTE"] == expected_remote, "Private NIX_REMOTE required")
    info = json.loads(cli(args.nix, "store", "info", "--json"))
    check(info.get("url") in (expected_remote, expected_remote.replace("local?", "local://?", 1)),
          f"Nix selected a different store: {info}")
    evidence["store"] = info
    for package in (args.bash, args.coreutils):
        # Query the PRIVATE DB; a host-only dependency must fail here.
        cli(args.nix, "path-info", "--recursive", "--json", package)
    store_tree = root / "store-root/nix/store"
    real_bash = store_tree / Path(args.bash).name / "bin/bash"
    real_coreutils = store_tree / Path(args.coreutils).name
    check(os.access(real_bash, os.X_OK) and (real_coreutils / "bin/mkdir").is_file(),
          "Pinned builder closures must exist in the private physical store")
    recipe = (HERE / "fixture.nix").read_text()
    for key, value in {"BASH": args.bash, "COREUTILS": args.coreutils}.items():
        recipe = recipe.replace("@" + key + "@", json.dumps(value))
    resources = root / "harness/share/nixharbor/recipes"
    resources.mkdir(parents=True)
    for name in ("nixpkgs-attr", "verified-deb-wrap", "verified-appimage-wrap"):
        (resources / (name + ".nix")).write_text(recipe)
    bindir = root / "harness/bin"
    bindir.mkdir()
    shutil.copyfile(args.driver, bindir / "nixharbor-real-storage")
    (bindir / "nixharbor-real-storage").chmod(0o700)
    evidence["inputs"] = {"bash": args.bash, "coreutils": args.coreutils,
                          "nixVersion": cli(args.nix, "--version").strip(),
                          "driverSha256": hashlib.sha256(Path(args.driver).read_bytes()).hexdigest(),
                          "recipeSha256": hashlib.sha256(recipe.encode()).hexdigest()}
    payloads = {v: json.dumps({"version": v, "padding": "w" * 16384}).encode() for v in ("one", "two")}
    artifacts = {v: {"version": v, "sha256": hashlib.sha256(data).hexdigest(), "size": len(data)}
                 for v, data in payloads.items()}
    entered, release = threading.Event(), threading.Event()
    server = PayloadServer(("127.0.0.1", 0), handler(payloads, entered, release))
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    url = f"http://127.0.0.1:{server.server_port}"
    driver = None
    cache = root / "cache/nixharbor"
    state = root / "state/nixharbor"
    ledger = state / "installed.json"
    preserved = {
        root / "home/Documents/user-video.bin": bytes(range(256)) + b"\0user data\n",
        root / "config/vlc/vlcrc": b"volume=37\n\0personal setting\xff",
        root / "data/vlc/playlist.m3u": b"#EXTM3U\nuser-video.bin\n",
    }

    def manifest():
        return json.loads(ledger.read_bytes())

    def canonical_target(link):
        check(link.parent == state / "roots" and link.is_symlink(), f"Not a managed out-link: {link}")
        target = Path(os.readlink(link))
        check(target.parent in (Path("/nix/store"), store_tree) and STORE_NAME.fullmatch(target.name),
              f"Root escaped private store: {link} -> {target}")
        canonical = Path("/nix/store") / target.name
        physical = store_tree / target.name
        check(physical.is_dir() and not physical.is_symlink(), f"Private output missing: {physical}")
        check(link.resolve(strict=True) in (canonical, physical), f"Unexpected out-link resolution: {link}")
        # Query only the private DB, then compare the scoped fixture through both
        # views: an overlay need not preserve the lower tree's inode numbers.
        data = json.loads(cli(args.nix, "path-info", "--json", str(canonical)))
        paths = set(data) if isinstance(data, dict) else {r["path"] for r in data}
        check(paths == {str(canonical)}, f"Private DB did not confirm output: {canonical}")
        entries = [(app, entry) for app, current in manifest()["apps"].items()
                   for entry in (current, current.get("previous", {})) if entry.get("root") == str(link)]
        check(len(entries) == 1, f"Out-link is not uniquely recorded: {link}")
        app, entry = entries[0]
        payload = physical / "payload.json"
        check(payload.is_file() and not payload.is_symlink() and payload.read_bytes() == payloads[entry["version"]],
              f"Private fixture payload missing or changed: {payload}")
        hashes = {}
        for relative in ("payload.json", "references", f"bin/{app}"):
            private_file, visible_file = physical / relative, canonical / relative
            check(private_file.is_file() and private_file.resolve().is_relative_to(physical),
                  f"Private fixture file escaped output: {private_file}")
            check(visible_file.is_file() and visible_file.resolve().is_relative_to(canonical),
                  f"Canonical fixture is unavailable: {visible_file}")
            private_bytes = private_file.read_bytes()
            check(visible_file.read_bytes() == private_bytes, f"Canonical/private fixture differs: {relative}")
            hashes[relative] = hashlib.sha256(private_bytes).hexdigest()
        evidence.setdefault("outputProofs", []).append({"link": str(link), "target": str(target),
            "canonical": str(canonical), "physical": str(physical), "sha256": hashes})
        return str(canonical)

    def closure(roots):
        paths = sorted({canonical_target(Path(p)) for p in roots})
        if not paths:
            return {}
        data = json.loads(cli(args.nix, "path-info", "--recursive", "--json", *paths))
        rows = data.items() if isinstance(data, dict) else ((r["path"], r) for r in data)
        result = {p: row["narSize"] for p, row in rows}
        check(set(paths) <= result.keys(), "Independent closure query omitted an output")
        check(all(isinstance(n, int) and n > 0 for n in result.values()), "Invalid independent NAR sizes")
        return result

    def registered(link):
        target = canonical_target(link)
        roots = cli(args.nix_store, "--query", "--roots", target).splitlines()
        evidence.setdefault("registeredRoots", []).append({"link": str(link), "roots": roots})
        check(any(line == str(link) or line == f"{link} -> {target}" or
                  line == f"{link} -> {store_tree / Path(target).name}" for line in roots),
              f"Private Nix DB does not protect the active out-link: {link}")

    def verify_usage(label):
        apps = manifest()["apps"]
        active = [entry["root"] for entry in apps.values()]
        previous = [entry["previous"]["root"] for entry in apps.values() if "previous" in entry]
        active_nars, previous_nars = closure(active), closure(previous)
        exclusive = {p: n for p, n in previous_nars.items() if p not in active_nars}
        expected = {
            "cacheBytes": sum(managed_cache(cache).values()),
            "activeBytes": ledger.stat().st_size + sum(Path(p).lstat().st_size for p in active),
            "previousBytes": sum(Path(p).lstat().st_size for p in previous),
            "activeClosureBytes": sum(active_nars.values()), "previousClosureBytes": sum(exclusive.values()),
        }
        actual = driver.call("usage")
        check(actual == expected, f"{label}: exact logical/NAR counts differ: {actual} != {expected}")
        evidence["usage"].append({"label": label, "actual": actual, "expected": expected,
                                  "activeNars": active_nars, "previousNars": previous_nars,
                                  "previousExclusiveNars": exclusive})
        return active_nars, previous_nars, exclusive

    def unchanged():
        for path, data in preserved.items():
            check(path.read_bytes() == data, f"Unrelated/user bytes changed: {path}")

    try:
        driver = Driver(root, url, env, evidence["api"])
        for path, data in preserved.items():
            write_private(path, data)
        driver.call("install", id="vlc", **artifacts["one"])
        first = Path(manifest()["apps"]["vlc"]["root"])
        first_target = canonical_target(first)
        registered(first)
        driver.call("open", id="vlc", version="one")
        verify_usage("first-install")

        driver.call("start", id="vlc", **artifacts["two"])
        check(entered.wait(timeout=15), "Real upgrade transfer never started")
        partial = cache / (artifacts["two"]["sha256"] + ".part")
        eventually(lambda: partial.exists() and partial.stat().st_size > 0, "No real partial download")
        check(driver.call("task", id="vlc")["running"], "Upgrade not active during cleanup")
        partial_before = partial.read_bytes()
        before = managed_cache(cache)
        result = driver.call("cache-clean")
        check(result == {"reclaimedBytes": artifacts["one"]["size"], "removed": 1, "busy": 1},
              f"Live transfer cleanup counts differ: {before}, {result}")
        check(partial.read_bytes() == partial_before, "Cleanup deleted/truncated active installer")
        release.set()
        driver.call("wait", id="vlc")
        check(driver.call("versions")["previous"] == {"vlc": "one"}, "Upgrade did not retain rollback")
        active_vlc = Path(manifest()["apps"]["vlc"]["root"])
        check(canonical_target(active_vlc) != first_target, "Versions are not distinct real Nix derivations")
        driver.call("open", id="vlc", version="two")
        # Another active output shares both dependency closures and the old leaf.
        # This catches summing closures instead of active union / previous difference.
        driver.call("install", id="gimp", **artifacts["one"])
        canonical_target(Path(manifest()["apps"]["gimp"]["root"]))
        driver.call("open", id="gimp", version="one")
        stale = cache / ("a" * 64 + ".part")
        write_private(stale, b"stale partial\0" * 7)
        preserved.update({
            cache / "notes.txt": b"unrelated cache file",
            cache / ("b" * 64 + ".banned.json"): b"{}",
            state / "roots/unrelated.txt": b"unrelated root metadata",
        })
        for path, data in list(preserved.items())[3:]:
            write_private(path, data)
        unrelated_link = state / "roots/unrelated-link"
        unrelated_link.symlink_to(root / "home/Documents/user-video.bin")
        active_nars, previous_nars, exclusive = verify_usage("upgraded-with-shared-active-closures")
        check(set(active_nars) & set(previous_nars) and exclusive, "Fixture lacks shared or previous-exclusive NARs")
        active_sets = [closure([e["root"]]) for e in manifest()["apps"].values()]
        check(sum(map(lambda c: sum(c.values()), active_sets)) > sum(active_nars.values()),
              "Fixture does not prove active union deduplication")

        # A separate process owns the same real app flock used by an installer.
        before_ledger, before_link = ledger.read_bytes(), os.readlink(first)
        with (state / "locks/vlc.lock").open("r+b") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            check(driver.call("previous-clean") == {"reclaimedBytes": 0, "removed": 0, "busy": 1},
                  "Cross-process installer app lock was not protected")
            check(ledger.read_bytes() == before_ledger and os.readlink(first) == before_link,
                  "Busy previous cleanup changed state")

        before_cache = managed_cache(cache)
        check(driver.call("cache-clean") == {"reclaimedBytes": sum(before_cache.values()),
                                               "removed": len(before_cache), "busy": 0},
              "Exact cache removal counts differ")
        check(not managed_cache(cache), "Managed cache payload remains")
        check(driver.call("cache-clean") == {"reclaimedBytes": 0, "removed": 0, "busy": 0}, "Cache not idempotent")
        verify_usage("cache-cleared")

        menu = root / "data/applications"
        launchers = {p: p.read_bytes() for p in menu.glob("nixharbor-*.desktop")}
        check(len(launchers) == 2, "Production desktop entries missing")
        active_links = {Path(e["root"]): os.readlink(e["root"]) for e in manifest()["apps"].values()}
        for path in active_links:
            registered(path)
        before_size, link_bytes = len(ledger.read_bytes()), first.lstat().st_size
        result = driver.call("previous-clean")
        shrink = before_size - len(ledger.read_bytes())
        check(shrink > 0 and result == {"reclaimedBytes": shrink + link_bytes, "removed": 1, "busy": 0},
              f"Manifest shrink plus removed previous link not counted exactly: {result}")
        check(not first.is_symlink() and not first.exists(), "Previous GC root still exists")
        check(driver.call("versions") == {"installed": {"gimp": "one", "vlc": "two"}, "previous": {}},
              "Previous metadata not retired or active metadata changed")
        check(driver.call("previous-clean") == {"reclaimedBytes": 0, "removed": 0, "busy": 0},
              "Previous cleanup not idempotent")
        driver.call("restore-rejected")
        for path, target in active_links.items():
            check(path.is_symlink() and os.readlink(path) == target and path.is_dir(), "Active root changed")
            registered(path)
        for path, data in launchers.items():
            check(path.read_bytes() == data, "Active desktop entry changed")
        # Cleanup only removes roots; no GC or store deletion is permitted.
        check((store_tree / Path(first_target).name).is_dir(), "Cleanup deleted Nix output instead of its root")
        verify_usage("previous-cleared")
        driver.close()
        driver = Driver(root, url, env, evidence["api"])
        check(driver.call("versions")["previous"] == {}, "Rollback resurrected after reopening Store")
        driver.call("open", id="vlc", version="two")
        driver.call("open", id="gimp", version="one")
        verify_usage("reopened")
        unchanged()
        check(unrelated_link.is_symlink() and unrelated_link.read_bytes() == preserved[root / "home/Documents/user-video.bin"],
              "Unrelated symlink changed")
        evidence["result"] = "PASS"
    finally:
        release.set()
        server.shutdown()
        server.server_close()
        thread.join(timeout=5)
        evidence["serverShutdown"] = {"port": server.server_port, "socketClosed": server.fileno() == -1,
                                      "threadStopped": not thread.is_alive()}
        if driver is not None:
            driver.close()
        check(server.fileno() == -1 and not thread.is_alive(), "Owned HTTP server did not stop")


def main():
    args = arguments()
    check(sys.platform == "linux", "Real storage acceptance requires Linux")
    lane, root = plain_absolute(args.lane), plain_absolute(args.run_dir)
    check(lane.is_dir() and root.parent == lane, "run-dir must be a direct fresh child of the existing lane")
    check(lane.stat().st_uid == os.geteuid(), "lane must be owned by the caller")
    for package in (args.bash, args.coreutils):
        check(Path(package).parent == Path("/nix/store") and STORE_NAME.fullmatch(Path(package).name),
              "Use pinned canonical /nix/store package roots")
    # Match production Store's Nix discovery; independent queries use the same tools.
    args.nix = next((p for p in ("/run/current-system/sw/bin/nix", "/nix/var/nix/profiles/default/bin/nix")
                     if os.access(p, os.X_OK)), "")
    args.nix_store = str(Path(args.nix).with_name("nix-store")) if args.nix else ""
    for executable in (args.driver, args.nix, args.nix_store):
        check(Path(executable).is_absolute() and os.access(executable, os.X_OK), "Executable missing or not absolute")
    if root.exists():
        check(root.is_dir() and root.stat().st_uid == os.geteuid() and
              {p.name for p in root.iterdir()} <= {"store-root"},
              "Refusing reused/non-fresh run directory (only a preseeded store-root is allowed)")
    else:
        root.mkdir(mode=0o700)
    # Preseeded stores must not redirect private DB/log/store writes to the host.
    for leaf in ("store-root", "store-root/nix/store", "store-root/nix/var/nix/db",
                 "store-root/nix/var/log/nix", "store-root/nix/var/nix/gcroots",
                 "store-root/nix/var/nix/profiles", "store-root/nix/var/nix/temproots"):
        plain_absolute(str(root / leaf))
    os.umask(0o077)
    with (root / ".real-storage-owner").open("x") as marker:
        marker.write(str(root))
    (root / "store-root").mkdir(mode=0o700, exist_ok=True)
    evidence = {"schema": 1, "version": "0.1.0", "run": str(root), "commands": [], "api": [], "usage": []}
    try:
        env = isolated_environment(root)
        run_scenarios(args, root, env, evidence)
    except BaseException as error:
        evidence.update(result="FAIL", error=str(error))
        raise
    finally:
        (root / "result.json").write_text(json.dumps(evidence, indent=2) + "\n")
    print(f"PASS: real storage acceptance; evidence: {root}/result.json")


if __name__ == "__main__":
    main()
