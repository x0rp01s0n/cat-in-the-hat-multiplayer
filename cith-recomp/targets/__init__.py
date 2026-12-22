"""Multi-target recompilation backend registry (Xbox PAL, Xbox NTSC, PlayStation 2)."""

from .registry import (
    DiscTargetInfo,
    Iso9660Volume,
    XdvdfsVolume,
    detect_target,
    inspect_elf32_mips,
    inspect_xbe,
)

__all__ = [
    "DiscTargetInfo",
    "Iso9660Volume",
    "XdvdfsVolume",
    "detect_target",
    "inspect_elf32_mips",
    "inspect_xbe",
]
