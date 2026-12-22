#!/usr/bin/env python3
"""Find the PAL House portal hook and emit a recompiler symbol map."""

import argparse
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile


def text_section(xbe):
    if not xbe.startswith(b"XBEH"):
        raise ValueError("not a valid disc executable")
    base = struct.unpack_from("<I", xbe, 0x104)[0]
    count, table = struct.unpack_from("<II", xbe, 0x11C)
    for i in range(count):
        flags, address, _, raw, size, name = struct.unpack_from("<6I", xbe, table - base + i * 56)
        if flags & 4 and xbe.startswith(b".text\0", name - base):
            return address, xbe[raw:raw + size]
    raise ValueError("no executable .text section")


def unique(pattern, code, label):
    matches = list(re.finditer(pattern, code, re.DOTALL))
    if len(matches) != 1:
        raise ValueError(f"expected one PAL {label}, found {len(matches)}")
    return matches[0]


def symbols(xbe):
    address, code = text_section(xbe)
    # The portal case checks nLevel >= 0, sets EXIT_HUB_TO_LEVEL, then stores nLevel.
    commit = unique(
        rb"\x83\x78\x04\x00\x7c\x18\xc7\x05(?P<state>.{4})\x03\x00\x00\x00"
        rb"\x8b\x4d\x84\x8b\x51\x04\x89\x15(?P<level>.{4})\xeb\x26",
        code, "portal commit",
    )
    # The original HUB_UpdateStates entry checks the same exit state before its state switch.
    entry = unique(
        rb"\x55\x8b\xec\x81\xec.{4}\x68.{4}\xe8.{4}\x83\xc4\x04"
        rb"\x68.{4}\xe8.{4}\x83\xc4\x04\xc7\x05.{4}\x01\x00\x00\x00\x83\x3d"
        + re.escape(commit["state"]) + rb"\x00",
        code[:commit.start()], "HUB_UpdateStates entry",
    )
    return {"symbols": [
        {"name": "HUB_UpdateStates", "kind": "function", "address": address + entry.start()},
        {"name": "LEVELEXIT_eExitState", "kind": "variable", "address": int.from_bytes(commit["state"], "little")},
        {"name": "LEVELEXIT_uRequestedLevel", "kind": "variable", "address": int.from_bytes(commit["level"], "little")},
    ]}


def read_xbe(source, xdvdfs):
    if source.is_dir():
        source = source / "default.xbe"
    if source.suffix.lower() not in (".iso", ".xiso"):
        return source.read_bytes()
    with tempfile.TemporaryDirectory(prefix="cith-pal-xbe-") as temp_dir:
        extracted = Path(temp_dir) / "default.xbe"
        subprocess.run([xdvdfs, "copy-out", str(source), "/default.xbe", str(extracted)], check=True)
        return extracted.read_bytes()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="original PAL disc image, default.xbe or extracted game folder")
    parser.add_argument("--xdvdfs", default="xdvdfs", help="path to xdvdfs when reading an ISO")
    parser.add_argument("--output", type=Path, help="write the symbol map here instead of stdout")
    args = parser.parse_args()
    try:
        result = json.dumps(symbols(read_xbe(args.source, args.xdvdfs)), indent=2)
        if args.output is None:
            print(result)
        else:
            args.output.write_text(result + "\n", encoding="utf-8")
    except (OSError, ValueError, struct.error, subprocess.CalledProcessError) as error:
        parser.exit(1, f"PAL portal symbols: {error}\n")


if __name__ == "__main__":
    main()
