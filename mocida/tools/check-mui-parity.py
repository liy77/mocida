#!/usr/bin/env python3
"""Check the documented component inventory against MUI's SDL dispatcher.

The catalog describes native subsets and separate experiments; this check
prevents missing or stale dispatch routes, not untested runtime parity.
"""

import argparse
import json
from pathlib import Path
import re
import sys


ROOT = Path(__file__).resolve().parents[2]
MATRIX = ROOT / "mocida/docs/mui-parity.json"
DISPATCHER = ROOT / "mocida-rs/mui-runtime/src/lib.rs"
ROUTE = re.compile(
    r'^\s*(?P<names>"[A-Za-z0-9]+"(?:\s*\|\s*"[A-Za-z0-9]+")*)'
    r'(?:[ \t]+if[^\n]*?)?[ \t]*=>\s*(?:\{\s*)?'
    r'(?P<builder>[\w:]+)\(ctx, el, layout\)',
    re.MULTILINE,
)


def source_routes():
    # Scope matches to the concrete dispatch. Other matches in lib.rs include
    # property names, aliases inside child nodes, and style helpers.
    source = DISPATCHER.read_text(encoding="utf-8").split("fn build_element(", 1)[1]
    dispatch = source.split("match el.name.as_str() {", 1)[1].split(
        "_ if !el.children.is_empty()", 1
    )[0]
    return {
        (route["builder"], component)
        for route in ROUTE.finditer(dispatch)
        for component in re.findall(r'"([A-Za-z0-9]+)"', route["names"])
    }


def check():
    data = json.loads(MATRIX.read_text(encoding="utf-8"))
    declared = set()
    subsets = set()
    for route in data["routes"]:
        native = set(route["native_subset"])
        components = set(route["components"])
        if not native <= components:
            raise ValueError(f"Native alias outside SDL route: {route}")
        if native and not route["limits"]:
            raise ValueError(f"Native subset needs limits: {route['handler']}")
        for name in components:
            key = (route["handler"], name)
            if key in declared:
                raise ValueError(f"Duplicate route: {key}")
            declared.add(key)
        subsets.update(native)
    actual = source_routes()
    missing = sorted(actual - declared)
    stale = sorted(declared - actual)
    if missing or stale:
        raise ValueError(f"MUI dispatcher changed: missing {missing}; stale {stale}")
    names = {name for _, name in actual}
    return {
        "dispatch_routes": len(actual),
        "component_names_including_aliases": len(names),
        "native_subset_names": sorted(subsets),
        "sdl_only_names": sorted(names - subsets),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", action="store_true", help="print exact counts and names")
    args = parser.parse_args()
    try:
        result = check()
    except (IndexError, KeyError, OSError, ValueError) as err:
        sys.exit(f"check-mui-parity: {err}")
    if args.json:
        print(json.dumps(result, indent=2))
    else:
        print(
            f"{result['dispatch_routes']} checked routes, "
            f"{result['component_names_including_aliases']} distinct names, "
            f"{len(result['native_subset_names'])} native subset, "
            f"{len(result['sdl_only_names'])} SDL only"
        )


if __name__ == "__main__":
    main()
