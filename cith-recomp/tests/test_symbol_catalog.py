from contextlib import redirect_stdout
from hashlib import sha256
import io
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import symbol_catalog


ENTRY = 0x11000
HANDLER = 0x12000
HELPER = 0x13000
STATE = 0x22000
MESSAGE = 0x23000


def function(start, name=None):
    return {
        "start": f"0x{start:08X}",
        "end": f"0x{start + 0x20:08X}",
        "size": 0x20,
        "name": name or f"sub_{start:08X}",
        "section": ".text",
        "calls_to": [],
        "called_by": [],
    }


def xref(source, target, kind):
    return {"from": f"0x{source:08X}", "to": f"0x{target:08X}", "type": kind}


def inputs():
    return {
        "analysis": {"title": "Catalog Fixture", "title_id": "0x56550028"},
        "functions": [function(ENTRY), {
            **function(HANDLER), "calls_to": [f"0x{HELPER:08X}"],
        }, function(HELPER)],
        "xrefs": [
            xref(ENTRY + 1, HANDLER, "call"),
            xref(ENTRY + 5, HANDLER, "call"),
            xref(ENTRY + 9, HELPER, "jump"),
            xref(ENTRY + 12, ENTRY + 18, "cond_jump"),
            xref(ENTRY + 20, ENTRY + 9, "jump"),
            xref(HANDLER + 1, MESSAGE, "data_imm"),
            xref(HANDLER + 6, MESSAGE, "data_read"),
            xref(HANDLER + 8, STATE, "data_read"),
            xref(HANDLER + 10, ENTRY, "data_imm"),
            xref(0x14001, MESSAGE, "data_imm"),
        ],
        "strings": [{"address": f"0x{MESSAGE:08X}", "string": "Choose a level",
                     "length": 14}],
        "identified": [
            {**function(HANDLER), "method": "crt_signature", "category": "crt",
             "confidence": 0.6, "identified_name": "probable_handler"},
            {**function(0x14000, "probable_thunk"), "method": "vtable_thunk",
             "category": "vtable_method", "confidence": 0.8},
        ],
        "symbols": {"symbols": [
            {"address": ENTRY, "kind": "function", "name": "XInputGetState",
             "library": "XAPILIB", "stack_bytes": 8},
            {"address": HANDLER, "kind": "function", "name": "CITH_ChooseLevel",
             "library": "CITH", "stack_bytes": 0},
            {"address": STATE, "kind": "variable", "name": "CITH_Choice",
             "library": "CITH"},
        ]},
        "aliases": [],
    }


class SymbolCatalogTest(unittest.TestCase):
    def test_preserves_generated_identity_and_name_provenance(self):
        catalog = symbol_catalog.build_catalog(**inputs())
        self.assertEqual(catalog["format"], 1)
        self.assertEqual(catalog["title"], "Catalog Fixture")
        entry, handler, helper = catalog["functions"]
        self.assertEqual((handler["address"], handler["size"], handler["generated"]),
                         (HANDLER, 0x20, "sub_00012000"))
        entry_names = {item["name"]: item["source"] for item in entry["names"]}
        handler_names = {item["name"]: item["source"] for item in handler["names"]}
        self.assertEqual(entry_names["XInputGetState"], "lift-binding")
        self.assertEqual(handler_names["sub_00012000"], "generated")
        self.assertEqual(handler_names["CITH_ChooseLevel"], "lift-binding")
        self.assertNotIn("probable_handler", handler_names)
        self.assertNotIn("probable_handler", catalog["names"])
        self.assertNotIn("probable_thunk", catalog["names"])
        self.assertEqual(handler["section"], ".text")
        self.assertEqual(handler["classification"], {
            "method": "crt_signature", "category": "crt",
            "confidence": 0.6, "identified_name": "probable_handler",
        })
        self.assertEqual(helper["generated"], "sub_00013000")
        self.assertEqual(catalog["names"]["sub_00012000"], [HANDLER])
        self.assertEqual(catalog["names"]["CITH_ChooseLevel"], [HANDLER])
        self.assertEqual(catalog["names"]["CITH_Choice"], [STATE])
        self.assertEqual(catalog["variables"], [
            {"address": STATE, "name": "CITH_Choice", "source": "lift-binding"},
        ])

    def test_groups_and_deduplicates_calls_and_string_references(self):
        entry, handler, helper = symbol_catalog.build_catalog(**inputs())["functions"]
        self.assertEqual(entry["calls"], [HANDLER])
        self.assertEqual(handler["called_by"], [ENTRY])
        self.assertEqual(handler["calls"], [HELPER])
        self.assertEqual(helper["called_by"], [HANDLER])
        self.assertEqual(entry["strings"], [])
        self.assertEqual(handler["strings"], [{"address": MESSAGE, "text": "Choose a level"}])
        self.assertEqual(handler["function_refs"], [{"site": HANDLER + 10, "target": ENTRY}])
        self.assertEqual(entry["referenced_by"], [{"site": HANDLER + 10, "function": HANDLER}])
        self.assertEqual(entry["called_by"], [])
        self.assertEqual(entry["branches"], [
            {"site": ENTRY + 12, "target": ENTRY + 18, "kind": "cond_jump"},
            {"site": ENTRY + 20, "target": ENTRY + 9, "kind": "jump"},
        ])

    def test_xref_is_owned_by_latest_entry_that_contains_it(self):
        data = inputs()
        inner = ENTRY + 0x10
        data["functions"].append({**function(inner), "size": 8, "end": f"0x{inner + 8:08X}"})
        data["xrefs"] = [
            xref(inner + 2, HANDLER, "call"),
            xref(inner + 8, HELPER, "call"),
            xref(ENTRY + 0x20, HELPER, "call"),
        ]
        rows = {row["address"]: row for row in symbol_catalog.build_catalog(**data)["functions"]}
        self.assertEqual(rows[ENTRY]["calls"], [HELPER])
        self.assertEqual(rows[inner]["calls"], [HANDLER])
        self.assertEqual(rows[HANDLER]["called_by"], [inner])
        self.assertEqual(rows[HELPER]["called_by"], [ENTRY, HANDLER])

    def test_curated_aliases_keep_ambiguous_names_as_sorted_unique_addresses(self):
        data = inputs()
        data["aliases"] = [
            {"address": HELPER, "name": "ChooseLevel"},
            {"address": f"0x{HANDLER:08X}", "name": "ChooseLevel", "kind": "function"},
            {"address": HANDLER, "name": "ChooseLevel"},
            {"address": STATE, "name": "CurrentChoice", "kind": "variable"},
        ]
        catalog = symbol_catalog.build_catalog(**data)
        self.assertEqual(catalog["names"]["ChooseLevel"], [HANDLER, HELPER])
        self.assertEqual(catalog["names"]["CurrentChoice"], [STATE])
        handler = catalog["functions"][1]
        self.assertEqual([row for row in handler["names"] if row["name"] == "ChooseLevel"],
                         [{"name": "ChooseLevel", "source": "curated"}])

    def test_function_names_only_attach_to_exact_disassembled_starts(self):
        data = inputs()
        data["aliases"] = [{"address": ENTRY + 1, "name": "NotAnEntry"}]
        data["symbols"]["symbols"].append(
            {"address": 0x14000, "kind": "function", "name": "NotDisassembled",
             "library": "CITH"},
        )
        catalog = symbol_catalog.build_catalog(**data)
        self.assertNotIn("NotAnEntry", catalog["names"])
        self.assertNotIn("NotDisassembled", catalog["names"])
        self.assertEqual([row["address"] for row in catalog["functions"]],
                         [ENTRY, HANDLER, HELPER])

    def test_rejects_duplicate_function_starts_and_malformed_addresses(self):
        data = inputs()
        data["functions"].append(function(ENTRY))
        with self.assertRaises(ValueError):
            symbol_catalog.build_catalog(**data)
        data = inputs()
        data["aliases"] = [{"address": "not-an-address", "name": "BrokenAlias"}]
        with self.assertRaises(ValueError):
            symbol_catalog.build_catalog(**data)

    def test_cli_resolves_pal_alias_only_for_matching_xbe(self):
        data = inputs()
        files = {
            "default_analysis.json": "analysis",
            "disasm/functions.json": "functions",
            "disasm/xrefs.json": "xrefs",
            "disasm/strings.json": "strings",
            "func_id/identified_functions.json": "identified",
            "default_xdk_symbols.json": "symbols",
        }
        pal_xbe = b"fixture PAL image"
        with TemporaryDirectory() as temp_dir:
            lift = Path(temp_dir)
            for filename, key in files.items():
                path = lift / filename
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(json.dumps(data[key]), encoding="utf-8")
            alias_file = lift / "pal_aliases.json"
            alias_file.write_text(json.dumps({
                "xbe_sha256": sha256(pal_xbe).hexdigest(),
                "symbols": [
                    {"address": HELPER, "name": "PAL_DoAction"},
                    {"address": HANDLER, "name": "PAL_DoAction"},
                ],
            }), encoding="utf-8")
            for image, name, status, expected in (
                (pal_xbe, "PAL_DoAction", 0, "0x00012000\n0x00013000\n"),
                (b"different XBE", "PAL_DoAction", 1, ""),
                (b"different XBE", "sub_00012000", 0, "0x00012000\n"),
            ):
                with self.subTest(image=image, name=name):
                    (lift / "default.xbe").write_bytes(image)
                    with patch.object(symbol_catalog, "PAL_ALIASES", alias_file), redirect_stdout(io.StringIO()) as out:
                        self.assertEqual(symbol_catalog.main([str(lift), "--resolve", name]), status)
                    self.assertEqual(out.getvalue(), expected)

    def test_find_matches_names_text_and_hints_without_resolving_hints(self):
        catalog = symbol_catalog.build_catalog(**inputs())
        for query in ("choose a LEVEL", "cith_choose", "probable_handler", "crt_signature"):
            self.assertEqual([row["address"] for row in symbol_catalog.find_functions(catalog, query)],
                             [HANDLER])
        self.assertNotIn("probable_handler", catalog["names"])
        self.assertEqual(list(symbol_catalog.find_functions(catalog, "not present")), [])


if __name__ == "__main__":
    unittest.main()
