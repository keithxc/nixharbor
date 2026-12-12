#!/usr/bin/env python3
"""Audit all twelve catalog apps on both Linux architectures, without installing.

Offline: python3 tools/catalog-audit.py --catalog-tool /path/to/nixharbor-catalog-tool
Eval: add --eval --vendor-dir /path/to/precache (wechat-{x86_64,aarch64}.deb).
Use --now YYYY-MM-DDTHH:MM:SSZ for historical/repeatable signature validation.
Requires jsonschema. Eval requires nix-instantiate and the pinned tree cached by
recipes/nixpkgs.nix; it never downloads vendor debs. NIX_REMOTE and all XDG
settings are inherited. Nix may populate the selected store/cache, but no build,
profile, out-link or GC root is requested. This is not desktop acceptance or the
runtime's persistent rollback check (covered by test_catalog).
"""

import argparse
import base64
import hashlib
import json
from pathlib import Path
import subprocess
import sys


ARCHES = ("x86_64-linux", "aarch64-linux")
APPS = {
    "vlc": ("VideoLAN", "GPL-2.0-or-later"),
    "wechat": ("Tencent", "Proprietary"),
    "qq": ("Tencent", "Proprietary"),
    "gimp": ("GIMP Project", "GPL-3.0-or-later"),
    "inkscape": ("Inkscape Project", "GPL-3.0-or-later"),
    "alacritty": ("Alacritty Project", "Apache-2.0"),
    "firefox": ("Mozilla", "MPL-2.0"),
    "libreoffice": ("The Document Foundation", "MPL-2.0 AND LGPL-3.0-or-later AND Apache-2.0"),
    "vscodium": ("VSCodium Project", "MIT"),
    "obs-studio": ("OBS Project", "GPL-2.0-or-later AND FDK-AAC"),
    "audacity": ("Audacity Team", "GPL-2.0-or-later AND GPL-3.0-only AND CC-BY-3.0"),
    "thunderbird": ("Mozilla", "MPL-2.0"),
}
# Independent expectations: never infer these from candidate/provenance/eval output.
PACKAGES = {
    "vlc": ("media", "pkgs/by-name/vl/vlc/package.nix", "vlc", "3.0.24", {"LGPL-2.1-or-later"}),
    "wechat": ("communication", "pkgs/by-name/we/wechat/package.nix", "wechat", "4.1.13.29", {"unfree"}),
    "qq": ("communication", "pkgs/by-name/qq/qq/package.nix", "qq", "3.2.35-2026-11-03", {"unfree"}),
    "gimp": ("graphics", "pkgs/applications/graphics/gimp/default.nix", "gimp", "3.2.8", {"GPL-3.0-or-later"}),
    "inkscape": ("graphics", "pkgs/applications/graphics/inkscape/default.nix", "inkscape", "1.4.4", {"GPL-3.0-or-later"}),
    "alacritty": ("utilities", "pkgs/by-name/al/alacritty/package.nix", "alacritty", "0.17.0", {"Apache-2.0"}),
    "firefox": ("internet", "pkgs/applications/networking/browsers/firefox/wrapper.nix", "firefox", "161.0.1", {"MPL-2.0"}),
    "libreoffice": ("office", "pkgs/applications/office/libreoffice/default.nix", "libreoffice", "26.8.3.1",
                    {"MPL-2.0", "LGPL-3.0-or-later", "Apache-2.0"}),
    "vscodium": ("development", "pkgs/applications/editors/vscode/vscodium.nix", "codium", "1.143.17232", {"MIT"}),
    "obs-studio": ("media", "pkgs/applications/video/obs-studio/default.nix", "obs", "33.0.3", {"GPL-2.0-or-later", "FDK-AAC"}),
    "audacity": ("media", "pkgs/by-name/au/audacity/package.nix", "audacity", "4.0.0",
                 {"GPL-2.0-or-later", "GPL-3.0-only", "CC-BY-3.0"}),
    "thunderbird": ("communication", "pkgs/applications/networking/mailreaders/thunderbird/wrapper.nix", "thunderbird", "161.0", {"MPL-2.0"}),
}
TERMS = {
    "wechat": "https://weixin.qq.com/cgi-bin/readtemplate?lang=zh_CN&t=weixin_agreement&s=default",
    "qq": "https://zc.qq.com/chs/agreement1_chs.html",
}


class AuditError(Exception):
    pass


def require(condition, message):
    if not condition:
        raise AuditError(message)


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, f"duplicate JSON key: {key}")
        result[key] = value
    return result


def load_json(path):
    return json.loads(Path(path).read_text(encoding="utf-8"), object_pairs_hook=unique_object)


def run(argv, timeout):
    result = subprocess.run(argv, text=True, capture_output=True, timeout=timeout, check=False)
    require(result.returncode == 0,
            f"{Path(argv[0]).name} exited {result.returncode}: {result.stderr.strip()[-4000:]}")
    return json.loads(result.stdout, object_pairs_hook=unique_object)


def check_bytes(path, entry, git_blob=False):
    path = Path(path)
    require(path.is_file(), f"missing source file: {path}")
    size = path.stat().st_size
    require(size == entry["size"], f"size mismatch: {path}: {size} != {entry['size']}")
    digest = hashlib.sha256()
    blob = hashlib.sha1()
    blob.update(f"blob {size}\0".encode())
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
            blob.update(chunk)
    require(digest.hexdigest() == entry["sha256"], f"SHA-256 mismatch: {path}")
    if git_blob:
        require(blob.hexdigest() == entry["gitBlobSha1"], f"Git blob SHA-1 mismatch: {path}")
    return {"path": str(path), "sha256": digest.hexdigest(), "size": size}


def keyed(items, key, expected, label):
    require(isinstance(items, list), f"{label} must be a list")
    result = {}
    for item in items:
        identity = key(item)
        require(identity not in result, f"duplicate {label}: {identity}")
        result[identity] = item
    require(set(result) == set(expected), f"{label} set mismatch: {list(result)}")
    return result


def provenance_audit(entries, apps, revision):
    require(isinstance(entries, list), "provenance must be a list")
    recipes = keyed([e for e in entries if e.get("payloadKind") == "nixpkgs-recipe-source"],
                    lambda e: e["appId"], APPS, "recipe provenance")
    metadata = keyed([e for e in entries if "upstreamPins" in e],
                     lambda e: e["appId"], TERMS, "metadata provenance")
    paths = {app: expected[1] for app, expected in PACKAGES.items()}
    require(all(entry["path"] == paths[app] for app, entry in recipes.items()),
            "recipe provenance path differs from reviewed package")
    for entry in entries:
        if "path" in entry:
            path = entry["path"]
            require(isinstance(path, str) and path.startswith("pkgs/")
                    and ".." not in Path(path).parts and Path(path).as_posix() == path,
                    "unsafe provenance path")
    require(all(e["path"].endswith("/sources.json") for e in metadata.values()),
            "expected upstream metadata paths")
    expected = {(app, path) for app, path in paths.items()}
    expected |= {(app, entry["path"]) for app, entry in metadata.items()}
    expected |= {("wechat", arch) for arch in ARCHES}
    records = keyed(entries, lambda e: (e["appId"], e.get("path", e.get("arch"))),
                    expected, "provenance entry")
    for app_id, app in apps.items():
        entry = records[app_id, paths[app_id]]
        upstream = f"https://raw.githubusercontent.com/NixOS/nixpkgs/{revision}/{paths[app_id]}"
        mirror = f"https://cdn.jsdmirror.com/gh/NixOS/nixpkgs@{revision}/{paths[app_id]}"
        require(entry["nixpkgsRevision"] == revision and entry["url"] == upstream
                and entry["cnCandidate"] == mirror, f"{app_id}: recipe provenance pin/URLs differ")
        require(entry["payloadKind"] == "nixpkgs-recipe-source", f"{app_id}: payload kind differs")
        require(len(entry["architectures"]) == 2 and set(entry["architectures"]) == set(ARCHES),
                f"{app_id}: provenance architectures differ")
        measured = entry["mirrorMeasurement"]
        require(measured["candidateUrl"] == mirror and measured.get("status", "measured") == "measured"
                and all(measured[k] == entry[k] for k in ("sha256", "size")),
                f"{app_id}: mirror measurement differs")
        require(entry["verifiedAt"] == app["lastVerifiedDate"] == measured["observedOn"],
                f"{app_id}: verification dates differ")
        for artifact in app["artifacts"]:
            arch = artifact["arch"]
            if app_id == "wechat":
                payload = records[app_id, arch]
                for field in ("recipeType", "sha256", "size", "cn", "global"):
                    require(payload[field] == artifact[field], f"{app_id}/{arch}: provenance {field} differs")
                require(payload["payloadKind"] == "vendor-deb" and payload["version"] == app["version"]
                        and payload["verifiedAt"] == app["lastVerifiedDate"],
                        f"{app_id}/{arch}: vendor provenance differs")
                urls = set(artifact["cn"] + artifact["global"])
                measurements = keyed(payload["deliveryMeasurements"], lambda m: m["url"],
                                     urls, "vendor delivery measurement")
                require(all(all(m[k] == artifact[k] for k in ("sha256", "size"))
                            for m in measurements.values()), f"{app_id}/{arch}: vendor measurement differs")
            else:
                require(artifact["recipeType"] == "nixpkgs-attr", f"{app_id}/{arch}: expected recipe source")
                require(all(artifact[k] == entry[k] for k in ("sha256", "size")),
                        f"{app_id}/{arch}: signed source digest/size differs")
                require(artifact["cn"] == [mirror] and artifact["global"] == [upstream],
                        f"{app_id}/{arch}: signed source URLs differ")
    for app_id in TERMS:
        for arch in ARCHES:
            pin = metadata[app_id]["upstreamPins"][arch]
            require(pin["version"] == apps[app_id]["version"], f"{app_id}/{arch}: upstream version differs")
            if app_id == "wechat":
                artifact = next(a for a in apps[app_id]["artifacts"] if a["arch"] == arch)
                sri = "sha256-" + base64.b64encode(bytes.fromhex(artifact["sha256"])).decode()
                require(pin["src"]["hash"] == sri and pin["upstream"]["url"] in artifact["global"],
                        f"{app_id}/{arch}: upstream vendor hash/URL differs")
    return paths, records


def offline(args, report):
    try:
        from jsonschema import Draft202012Validator
        from jsonschema.exceptions import SchemaError
    except ImportError as error:
        raise AuditError("python jsonschema is required (Draft202012Validator)") from error
    verify = [str(args.catalog_tool), "verify", "--catalog", str(args.catalog),
              "--signature", str(args.signature)]
    if args.now:
        verify += ["--now", args.now]
    signed = run(verify, args.timeout)
    require(signed.get("trust") == "embedded", "runtime embedded signature trust required")
    report["signature"] = signed
    require(signed.get("sha256") == hashlib.sha256(args.catalog.read_bytes()).hexdigest(),
            "verified catalog digest differs")
    catalog, schema = load_json(args.catalog), load_json(args.schema)
    require(schema.get("$schema") == "https://json-schema.org/draft/2020-12/schema",
            "schema must declare draft 2020-12")
    try:
        Draft202012Validator.check_schema(schema)
    except SchemaError as error:
        raise AuditError(f"invalid schema: {error.message}") from error
    validator = Draft202012Validator(schema, format_checker=Draft202012Validator.FORMAT_CHECKER)
    errors = sorted(validator.iter_errors(catalog), key=lambda e: str(e.json_path))
    require(not errors, "schema: " + "; ".join(f"{e.json_path}: {e.message}" for e in errors[:8]))
    report["schema"] = {"draft": "2020-12", "formatChecker": True, "ok": True}
    apps = keyed(catalog["apps"], lambda app: app["appId"], APPS, "catalog app")
    require(signed.get("apps") == len(APPS) and signed.get("catalogVersion") == catalog["catalogVersion"],
            "runtime catalog summary differs")
    # The production verifier enforces recipe URL/revision allowlists; eval
    # executes the actual recipe's attribute selection, without parsing code.
    for app_id, app in apps.items():
        publisher, license_id = APPS[app_id]
        require((app["publisher"], app["license"]) == (publisher, license_id),
                f"{app_id}: publisher/license differs")
        require((app["category"], app["version"]) == (PACKAGES[app_id][0], PACKAGES[app_id][3]),
                f"{app_id}: category/version differs from reviewed pin")
        require(app["requiresConsent"] == (app_id in TERMS), f"{app_id}: consent differs")
        require(all(isinstance(app[k], str) and app[k].strip()
                    for k in ("publisher", "license", "redistribution", "lastVerifiedDate")),
                f"{app_id}: incomplete licensing/redistribution metadata")
        artifacts = keyed(app["artifacts"], lambda a: a["arch"], ARCHES, f"{app_id} architecture")
        for arch in ARCHES:
            artifact = artifacts[arch]
            require(artifact["recipeType"] == ("verified-deb-wrap" if app_id == "wechat" else "nixpkgs-attr"),
                    f"{app_id}/{arch}: unexpected recipe type for full catalog audit")
            report["artifacts"].append({"appId": app_id, "arch": arch, "recipeType": artifact["recipeType"],
                                        "offline": True, "eval": "not-requested", "agreement": TERMS.get(app_id),
                                        "catalogLicense": app["license"]})
    paths, records = provenance_audit(load_json(args.provenance), apps, catalog["nixpkgsRevision"])
    report["provenance"] = {"entries": len(records), "ok": True}
    return catalog, apps, paths, records


def nix_string(value):
    # JSON escapes are Nix string compatible except interpolation must be escaped.
    return json.dumps(str(value)).replace("${", r"\${")


def check_package(app_id, arch, evaluated):
    category, path, executable, version, license_ids = PACKAGES[app_id]
    require(evaluated["attribute"] == app_id and evaluated["recipePath"] == path
            and evaluated["category"] == category, f"{app_id}/{arch}: package selection differs")
    require(evaluated["mainProgram"] == executable, f"{app_id}/{arch}: executable differs")
    require(evaluated["system"] == arch and evaluated["supported"] is True,
            f"{app_id}/{arch}: package architecture differs")
    require(evaluated["version"] == version, f"{app_id}/{arch}: package version differs")
    licenses = evaluated["licenses"]
    require(isinstance(licenses, list) and len(licenses) == len(license_ids)
            and {item["id"] for item in licenses} == license_ids,
            f"{app_id}/{arch}: pinned license set differs")
    require(all(item["free"] is (app_id not in TERMS) for item in licenses),
            f"{app_id}/{arch}: license freedom differs")
    require(evaluated["derivation"].startswith("/nix/store/") and evaluated["derivation"].endswith(".drv")
            and evaluated["output"].startswith("/nix/store/"), f"{app_id}/{arch}: missing evaluated derivation/output")


def check_tree(tree, records):
    tree = tree.resolve()
    require(tree.is_dir(), f"pinned tree is not locally readable: {tree}")
    for (app_id, path), entry in records.items():
        if "path" in entry:
            source = (tree / path).resolve()
            require(source.is_relative_to(tree), "provenance path escapes pinned tree")
            check_bytes(source, entry, git_blob=True)
            if path.endswith("/sources.json"):
                require(load_json(source) == entry["upstreamPins"], f"{app_id}: upstreamPins differ from real bytes")


def evaluate(args, report, catalog, apps, paths, records):
    require(args.vendor_dir is not None, "--eval requires --vendor-dir with both precached WeChat debs")
    revision = catalog["nixpkgsRevision"]
    command = [args.nix_instantiate, "--eval", "--strict", "--json", "--read-write-mode"]
    tree_expr = (f'(import (builtins.toPath {nix_string(args.repo / "recipes/nixpkgs.nix")}) '
                 f'{{ revision = {nix_string(revision)}; system = "x86_64-linux"; }}).tree')
    logical_tree = run(command + ["--expr", f"toString ({tree_expr})"], args.timeout)
    tree = (args.pinned_tree_dir or Path(logical_tree)).resolve()
    report.update({"pinnedTree": logical_tree, "pinnedTreeDir": str(tree)})
    check_tree(tree, records)
    failures = []
    for row in report["artifacts"]:
        app_id, arch = row["appId"], row["arch"]
        app = apps[app_id]
        artifact = next(a for a in app["artifacts"] if a["arch"] == arch)
        try:
            if app_id == "wechat":
                source = args.vendor_dir / f"wechat-{arch.removesuffix('-linux')}.deb"
            else:
                source = tree / paths[app_id]
            row["source"] = check_bytes(source, artifact)
            argv = command + [str(Path(__file__).with_suffix(".nix"))]
            values = {"recipesDir": str(args.repo / "recipes"), "revision": revision,
                      "appId": app_id, "system": arch, "sha256": artifact["sha256"],
                      "source": str(source.resolve()), "recipeType": artifact["recipeType"]}
            for key, value in values.items():
                argv += ["--argstr", key, value]
            evaluated = run(argv, args.timeout)
            row["package"] = evaluated
            check_package(app_id, arch, evaluated)
            if app_id == "vlc":
                row["licenseDifference"] = "Pinned VLC packaging: LGPL-2.1-or-later; catalog player: GPL-2.0-or-later"
            if app_id == "wechat":
                require(evaluated["source"]["sha256"] == artifact["sha256"] and evaluated["source"]["passthruMatches"],
                        f"{app_id}/{arch}: actual recipe source differs")
            row["eval"] = "passed"
        except (AuditError, OSError, ValueError, KeyError, subprocess.TimeoutExpired) as error:
            row.update({"eval": "failed", "error": str(error)})
            failures.append(f"{app_id}/{arch}: {error}")
    require(not failures, "; ".join(failures))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--repo", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--catalog-tool", required=True, type=Path, help="compiled runtime catalog verifier; embedded trust only")
    parser.add_argument("--catalog", type=Path, help="default: repo/catalog/sample-catalog.json")
    parser.add_argument("--signature", type=Path, help="default: repo/catalog/sample-catalog.json.sig")
    parser.add_argument("--schema", type=Path, help="default: repo/catalog/schema.json")
    parser.add_argument("--provenance", type=Path, help="default: repo/catalog/source-provenance.json")
    parser.add_argument("--now", help="UTC passed to the runtime verifier; default: actual clock")
    parser.add_argument("--eval", action="store_true", help="evaluate all 24 actual recipes; never build/install")
    parser.add_argument("--vendor-dir", type=Path, help="explicit directory containing wechat-x86_64.deb and wechat-aarch64.deb")
    parser.add_argument("--pinned-tree-dir", type=Path, help="verify source bytes in this physical pinned tree (also works offline)")
    parser.add_argument("--nix-instantiate", default="nix-instantiate")
    parser.add_argument("--timeout", type=int, default=300, help="per-command timeout in seconds (default: 300)")
    args = parser.parse_args()
    report = {"ok": False, "mode": "eval" if args.eval else "offline", "expectedArtifacts": 24,
              "artifacts": [], "errors": [], "scope": "integrity/evaluation; no build, install or persistent rollback acceptance"}
    try:
        require(args.timeout > 0, "--timeout must be positive")
        args.repo = args.repo.resolve()
        args.catalog_tool = args.catalog_tool.resolve()
        for name, default in (("catalog", "sample-catalog.json"), ("signature", "sample-catalog.json.sig"),
                              ("schema", "schema.json"), ("provenance", "source-provenance.json")):
            setattr(args, name, (getattr(args, name) or args.repo / "catalog" / default).resolve())
        if args.vendor_dir:
            args.vendor_dir = args.vendor_dir.resolve()
        inputs = offline(args, report)
        if args.pinned_tree_dir and not args.eval:
            check_tree(args.pinned_tree_dir, inputs[3])
            report["pinnedTreeDir"] = str(args.pinned_tree_dir.resolve())
        if args.eval:
            evaluate(args, report, *inputs)
        keyed(report["artifacts"], lambda row: (row["appId"], row["arch"]),
              {(app, arch) for app in APPS for arch in ARCHES}, "audit result")
        require(len(report["artifacts"]) == 24, "expected exactly 24 audit results")
        report["ok"] = True
    except (AuditError, OSError, ValueError, KeyError, TypeError, IndexError, subprocess.TimeoutExpired) as error:
        report["errors"].append(str(error))
    print(json.dumps(report, ensure_ascii=False, indent=2, sort_keys=True))
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
