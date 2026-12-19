"""§3 dependency-vulnerability gate: the pinned vcpkg closure against the OSV database.

Scans the dependency closure of the repository's `vcpkg.json` exactly as the
`builtin-baseline` pins it: every port of the transitive closure (host tools
included) is resolved to its pinned version through the registry's
`versions/baseline.json` at that same commit, and every (port, version) pair is
queried against the OSV `vcpkg` ecosystem (the source Dependabot's vcpkg
security updates use). A pinned closure member with a known advisory fails the
gate: the family upgrades or replaces the dependency - it never ships a pinned
vulnerable version silently.

Receipts (measured 2026-12-17, wiring time):
  * osv-scanner 2.8.0 cannot parse `vcpkg.json` ("no extractor suitable to
    this file"), so the manifest is scanned directly against the OSV API.
  * The `vcpkg` OSV ecosystem is REAL (a bogus ecosystem name is rejected with
    HTTP 400) but SPARSE: 0 records even for zlib/openssl any-version. The
    gate is green because the source is sparse today, NOT because the closure
    is proven clean. A control query against a data-rich ecosystem runs first:
    if the control cannot report at least one advisory the gate FAILS (exit 2),
    so a broken API path can never masquerade as a clean scan.

Exit codes (same contract as tools/check_vk_extensions.py):
    0 - no advisory affects the pinned closure (and the control probe worked)
    1 - at least one pinned closure member has a known advisory
    2 - environment problem (network, manifest or registry failure)

Usage: python tools/check_vcpkg_advisories.py [path/to/vcpkg.json]
           [--baseline <sha>] [--json] [--quiet]
"""

from __future__ import annotations

import argparse
import json
import sys
import urllib.error
import urllib.request
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
VCPKG_REGISTRY = "https://raw.githubusercontent.com/microsoft/vcpkg"
OSV_QUERY = "https://api.osv.dev/v1/query"
OSV_QUERYBATCH = "https://api.osv.dev/v1/querybatch"
# Control probe: a package+version with known advisories in a data-rich OSV
# ecosystem. Proves the query path and the response parsing on every run.
CONTROL = {"package": {"name": "urllib3", "ecosystem": "PyPI"}, "version": "2.0.0"}
CONTROL_MIN_ADS = 1


def fetch(url: str) -> bytes:
    with urllib.request.urlopen(url, timeout=30) as response:  # nosec B310
        return response.read()


def post(url: str, payload: dict) -> dict:
    request = urllib.request.Request(
        url, data=json.dumps(payload).encode(), headers={"Content-Type": "application/json"}
    )
    with urllib.request.urlopen(request, timeout=30) as response:  # nosec B310
        return json.loads(response.read().decode())


def pinned_versions(baseline: str) -> dict[str, str]:
    """port -> pinned version string, from the registry at the manifest's baseline commit."""
    data = json.loads(fetch(f"{VCPKG_REGISTRY}/{baseline}/versions/baseline.json").decode())
    versions: dict[str, str] = {}
    for port, entry in data.get("default", {}).items():
        versions[port] = entry["baseline"] if isinstance(entry, dict) else str(entry)
    return versions


def port_dependencies(baseline: str, port: str, cache: dict[str, list[str]]) -> list[str]:
    """Direct dependency port names of one port (feature and host deps included)."""
    if port in cache:
        return cache[port]
    try:
        manifest = json.loads(fetch(f"{VCPKG_REGISTRY}/{baseline}/ports/{port}/vcpkg.json").decode())
    except urllib.error.HTTPError:
        cache[port] = []
        return cache[port]
    names: list[str] = []

    def collect(deps: object) -> None:
        if not isinstance(deps, list):
            return
        for dep in deps:
            name = dep["name"] if isinstance(dep, dict) else dep
            if isinstance(name, str) and name not in names:
                names.append(name)
            if isinstance(dep, dict):
                collect(dep.get("dependencies", []))  # feature-level nested deps

    collect(manifest.get("dependencies", []))
    for feature in manifest.get("features", {}).values():
        collect(feature.get("dependencies", []))
    cache[port] = names
    return names


def closure(baseline: str, roots: list[str]) -> list[str]:
    """Transitive closure of port names over the registry at one baseline commit."""
    cache: dict[str, list[str]] = {}
    seen: list[str] = []
    queue = list(roots)
    while queue:
        port = queue.pop()
        if port in seen:
            continue
        seen.append(port)
        queue.extend(port_dependencies(baseline, port, cache))
    return seen


def scan(manifest_path: Path, baseline_override: str | None, use_json: bool, quiet: bool) -> int:
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        baseline = baseline_override or manifest["builtin-baseline"]
    except (OSError, KeyError, json.JSONDecodeError) as error:
        print(f"error: cannot read {manifest_path}: {error}")
        return 2

    roots = [d["name"] if isinstance(d, dict) else d for d in manifest.get("dependencies", [])]
    if not roots:
        print(f"error: {manifest_path} declares no dependencies")
        return 2

    # Overrides pin exact versions locally and win over the baseline.
    overrides = {o["name"]: str(o.get("version", "")) for o in manifest.get("overrides", [])}

    try:
        versions = pinned_versions(baseline)
        ports = closure(baseline, roots)
    except (urllib.error.URLError, json.JSONDecodeError, KeyError) as error:
        print(f"error: registry resolution failed at baseline {baseline[:14]}: {error}")
        return 2

    queries = []
    resolved = []
    for port in ports:
        version = overrides.get(port) or versions.get(port)
        if not version:
            continue  # not a versioned registry port (meta port or virtual)
        resolved.append((port, version))
        queries.append({"package": {"name": port, "ecosystem": "vcpkg"}, "version": version})

    # Control probe first: a broken query path must fail the gate, never pass it.
    try:
        control = post(OSV_QUERY, CONTROL).get("vulns", [])
    except (urllib.error.URLError, json.JSONDecodeError) as error:
        print(f"error: OSV control probe failed: {error}")
        return 2
    if len(control) < CONTROL_MIN_ADS:
        print("error: OSV control probe returned no advisory - the query path is broken; not a clean scan")
        return 2

    try:
        results = post(OSV_QUERYBATCH, {"queries": queries}).get("results", [])
    except (urllib.error.URLError, json.JSONDecodeError) as error:
        print(f"error: OSV querybatch failed: {error}")
        return 2

    findings = []
    for (port, version), result in zip(resolved, results):
        for vuln in result.get("vulns", []):
            findings.append((port, version, vuln.get("id", "?"), vuln.get("summary", "")))

    if use_json:
        print(json.dumps({"baseline": baseline, "ports": len(resolved), "findings": findings}, indent=2))
    else:
        if not quiet:
            print(f"manifest            : {manifest_path}")
            print(f"baseline            : {baseline}")
            print(f"pinned closure      : {len(resolved)} port(s) from {len(roots)} direct dependenc(ies)")
            print(f"control probe       : OK ({len(control)} known advisory(ies) reachable)")
        for port, version, vid, summary in findings:
            print(f"FINDING {port}@{version}: {vid} - {summary}")
        if findings:
            print(f"{len(findings)} finding(s): a pinned closure member has a known advisory")
        elif not quiet:
            print("OK - no advisory affects the pinned closure")
            print("(the vcpkg OSV ecosystem is sparse today - green means 'no known record', not 'proven clean')")
    return 1 if findings else 0


def main() -> int:
    parser = argparse.ArgumentParser(description="OSV advisory gate over the pinned vcpkg closure")
    parser.add_argument("manifest", nargs="?", default=str(REPO / "vcpkg.json"))
    parser.add_argument("--baseline", help="override the builtin-baseline commit")
    parser.add_argument("--json", action="store_true", help="machine-readable output")
    parser.add_argument("--quiet", action="store_true", help="print findings only")
    args = parser.parse_args()
    return scan(Path(args.manifest), args.baseline, args.json, args.quiet)


if __name__ == "__main__":
    sys.exit(main())
