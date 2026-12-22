#!/usr/bin/env python3
"""Pure-Python read-only Xbox XDVDFS (XISO / Redump ISO) unpacker.

Eliminates the need for end users to install an external `xdvdfs` binary on
Linux, macOS, or Windows when importing their own retail Xbox disc image.
"""

from __future__ import annotations

import argparse
from pathlib import Path
import struct

SECTOR_SIZE = 2048
MAGIC = b"MICROSOFT*XBOX*MEDIA"
VOLUME_SECTOR = 32
ATTR_DIRECTORY = 0x10

# Common XDVDFS game partition offsets inside Xbox ISO formats:
# - 0x00000000: trimmed XISO
# - 0x18300000: full Redump original Xbox (XGD1) DVD image (387 MiB video partition)
# - 0x0FD90000: XGD2
# - 0x02080000: XGD3
KNOWN_PARTITION_OFFSETS = (0x0, 0x18300000, 0x0FD90000, 0x02080000)


def _check_header(fh, base_offset: int) -> tuple[int, int] | None:
    fh.seek(base_offset + VOLUME_SECTOR * SECTOR_SIZE)
    sector = fh.read(SECTOR_SIZE)
    if len(sector) != SECTOR_SIZE:
        return None
    if sector[:20] != MAGIC or sector[0x7EC:0x800] != MAGIC:
        return None
    root_sector, root_size = struct.unpack_from("<II", sector, 20)
    return root_sector, root_size


def find_partition(fh) -> tuple[int, int, int]:
    """Locate the XDVDFS game partition and return (base_offset, root_sector, root_size)."""
    fh.seek(0, 2)
    file_size = fh.tell()
    for base in KNOWN_PARTITION_OFFSETS:
        if base + (VOLUME_SECTOR + 1) * SECTOR_SIZE <= file_size:
            found = _check_header(fh, base)
            if found is not None:
                return base, found[0], found[1]
    raise ValueError(
        "not a recognized Xbox XDVDFS / Redump ISO image "
        "(missing MICROSOFT*XBOX*MEDIA volume header)"
    )


def _walk_directory(fh, base_offset: int, dir_sector: int, dir_size: int, rel_dir: Path, entries: list):
    if dir_size == 0:
        return
    if dir_size > 32 * 1024 * 1024:
        raise ValueError(f"XDVDFS directory table unexpectedly large ({dir_size} bytes)")
    fh.seek(base_offset + dir_sector * SECTOR_SIZE)
    table = fh.read(dir_size)
    if len(table) != dir_size:
        raise ValueError("truncated XDVDFS directory table")

    visited = set()
    stack = [0]
    while stack:
        offset = stack.pop()
        if offset in visited or offset + 14 > dir_size:
            continue
        visited.add(offset)
        left, right, sector, size, attrs, name_len = struct.unpack_from("<HHIIBB", table, offset)
        if right and right != 0xFFFF:
            stack.append(right * 4)
        if left and left != 0xFFFF:
            stack.append(left * 4)
        name_end = offset + 14 + name_len
        if name_end > dir_size:
            raise ValueError("corrupt XDVDFS entry name length")
        raw_name = table[offset + 14:name_end]
        name = raw_name.decode("latin-1")
        if not name or name in (".", "..") or "/" in name or "\\" in name or "\x00" in name:
            raise ValueError(f"unsafe XDVDFS entry name: {name!r}")
        rel_path = rel_dir / name
        if attrs & ATTR_DIRECTORY:
            entries.append((True, rel_path, sector, size))
            _walk_directory(fh, base_offset, sector, size, rel_path, entries)
        else:
            entries.append((False, rel_path, sector, size))


def unpack_iso(iso_path: Path, dest_dir: Path, *, on_progress=None) -> int:
    """Extract all files from an Xbox XDVDFS ISO into dest_dir (read-only on iso_path)."""
    iso_path = Path(iso_path)
    dest_dir = Path(dest_dir)
    dest_dir.mkdir(parents=True, exist_ok=True)

    with iso_path.open("rb") as fh:
        base_offset, root_sector, root_size = find_partition(fh)
        entries: list[tuple[bool, Path, int, int]] = []
        _walk_directory(fh, base_offset, root_sector, root_size, Path(), entries)

        total_bytes = sum(size for is_dir, _, _, size in entries if not is_dir)
        copied_bytes = 0
        file_count = 0
        chunk_size = 1024 * 1024

        for is_dir, rel_path, sector, size in entries:
            target = dest_dir / rel_path
            if is_dir:
                target.mkdir(parents=True, exist_ok=True)
                continue
            target.parent.mkdir(parents=True, exist_ok=True)
            fh.seek(base_offset + sector * SECTOR_SIZE)
            remaining = size
            with target.open("wb") as out:
                while remaining > 0:
                    buf = fh.read(min(chunk_size, remaining))
                    if not buf:
                        raise ValueError(f"truncated ISO while extracting {rel_path.as_posix()}")
                    out.write(buf)
                    remaining -= len(buf)
                    copied_bytes += len(buf)
            file_count += 1
            if on_progress is not None:
                on_progress(copied_bytes, total_bytes, rel_path.as_posix())
    return file_count


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("iso", type=Path, help="Input Xbox ISO / XISO image")
    parser.add_argument("destination", type=Path, help="Output directory")
    args = parser.parse_args()
    count = unpack_iso(args.iso, args.destination)
    print(f"Extracted {count} files to {args.destination}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
