#!/usr/bin/env python3
"""Index a recompiler lift without changing its code or bindings."""

import argparse
from bisect import bisect_right
from collections import defaultdict
import hashlib
from itertools import accumulate
import json
from pathlib import Path


PAL_ALIASES = Path(__file__).with_name("pal_gameplay_symbols.json")
CLASSIFICATION = ("method", "category", "subcategory", "confidence",
                  "identified_name", "vtable_addr", "vtable_index")


def address(value):
    return int(value, 0) if isinstance(value, str) else value


def build_catalog(analysis, functions, xrefs, strings, identified, symbols, aliases):
    rows = {}
    names = defaultdict(set)
    outgoing, incoming, string_refs = (defaultdict(set) for _ in range(3))

    def add_name(row, name, source, note=None):
        symbol = {"name": name, "source": source}
        if note:
            symbol["note"] = note
        if symbol not in row["names"]:
            row["names"].append(symbol)
        names[name].add(row["address"])

    for fn in functions:
        start = address(fn["start"])
        if start in rows:
            raise ValueError(f"duplicate disassembled function at 0x{start:08X}")
        size = fn.get("size", 0) or address(fn["end"]) - start
        generated = fn.get("name") or f"sub_{start:08X}"
        row = rows[start] = {
            "address": start, "size": size, "section": fn.get("section", ""),
            "generated": generated, "names": [], "branches": [],
            "function_refs": [], "referenced_by": [],
        }
        add_name(row, generated, "generated")
        outgoing[start].update(map(address, fn.get("calls_to", ())))

    starts = sorted(rows)
    furthest_ends = list(accumulate((va + rows[va]["size"] for va in starts), max))
    text = {address(s["address"]): s["string"] for s in strings}
    for ref in xrefs:
        kind = ref["type"]
        if kind not in ("call", "jump", "cond_jump", "data_read", "data_imm"):
            continue
        site, target = address(ref["from"]), address(ref["to"])
        index = bisect_right(starts, site) - 1
        # Shared code tails overlap: use the nearest entry that contains the site.
        while index >= 0 and site < furthest_ends[index]:
            start = starts[index]
            row = rows[start]
            if site < start + row["size"]:
                break
            index -= 1
        else:
            continue
        if kind == "call":
            outgoing[start].add(target)
        elif kind in ("jump", "cond_jump"):
            if start <= target < start + row["size"]:
                row["branches"].append({"site": site, "target": target, "kind": kind})
        else:
            if target in text:
                string_refs[start].add(target)
            if kind == "data_imm" and target in rows:
                row["function_refs"].append({"site": site, "target": target})
                rows[target]["referenced_by"].append({"site": site, "function": start})

    for caller, targets in outgoing.items():
        for target in targets:
            incoming[target].add(caller)
    for start, row in rows.items():
        row["calls"] = sorted(outgoing[start])
        row["called_by"] = sorted(incoming[start])
        row["strings"] = [{"address": va, "text": text[va]} for va in sorted(string_refs[start])]

    # func_id also proposes interior vtable thunks. Only annotate known starts.
    for fn in identified:
        row = rows.get(address(fn["start"]))
        if row is not None and fn.get("method") not in (None, "none"):
            row["classification"] = {key: fn[key] for key in CLASSIFICATION if key in fn}

    variables = []
    for entries, source in ((symbols["symbols"], "lift-binding"), (aliases, "curated")):
        for symbol in entries:
            va = address(symbol["address"])
            name, kind = symbol["name"], symbol.get("kind", "function")
            if kind == "function" and va in rows:
                add_name(rows[va], name, source, symbol.get("note"))
            elif kind == "variable":
                variables.append({"address": va, "name": name, "source": source})
                names[name].add(va)

    return {
        "format": 1, "title": analysis.get("title", ""),
        "functions": [rows[va] for va in starts],
        "variables": sorted(variables, key=lambda row: (row["address"], row["name"])),
        "names": {name: sorted(values) for name, values in sorted(names.items())},
    }


def read_json(path):
    with path.open(encoding="utf-8") as file:
        return json.load(file)


def read_lift(lift):
    pal = read_json(PAL_ALIASES)
    digest = hashlib.sha256((lift / "default.xbe").read_bytes()).hexdigest()
    aliases = pal["symbols"] if digest == pal["xbe_sha256"] else []
    inputs = (
        "default_analysis.json", "disasm/functions.json", "disasm/xrefs.json",
        "disasm/strings.json", "func_id/identified_functions.json", "default_xdk_symbols.json",
    )
    catalog = build_catalog(*(read_json(lift / path) for path in inputs), aliases=aliases)
    catalog["xbe_sha256"] = digest
    return catalog


def write_catalog(lift, output=None):
    catalog = read_lift(lift)
    output = output or lift / "symbol_catalog.json"
    with output.open("w", encoding="utf-8", newline="\n") as file:
        json.dump(catalog, file, indent=2)
        file.write("\n")
    return output


def find_functions(catalog, query):
    query = query.casefold()
    for row in catalog["functions"]:
        if (any(query in symbol["name"].casefold() for symbol in row["names"])
                or any(query in ref["text"].casefold() for ref in row["strings"])
                or any(query in str(value).casefold() for value in row.get("classification", {}).values())):
            yield row


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("lift", type=Path, help="directory containing the local lift artifacts")
    action = parser.add_mutually_exclusive_group()
    action.add_argument("--output", type=Path, help="catalog file (default: lift/symbol_catalog.json)")
    action.add_argument("--resolve", metavar="NAME", help="print every guest address for an exact name")
    action.add_argument("--find", metavar="TEXT", help="find functions by name, referenced text or classification")
    args = parser.parse_args(argv)
    try:
        if args.resolve is not None:
            matches = read_lift(args.lift)["names"].get(args.resolve, ())
            for va in matches:
                print(f"0x{va:08X}")
            return 0 if matches else 1
        if args.find is not None:
            matches = list(find_functions(read_lift(args.lift), args.find))
            print(json.dumps(matches, indent=2))
            return 0 if matches else 1
        print(write_catalog(args.lift, args.output))
    except (OSError, ValueError, KeyError) as error:
        parser.exit(1, f"Symbol catalog: {error}\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
