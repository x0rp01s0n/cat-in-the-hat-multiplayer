#!/usr/bin/env python3
"""Binary-neutral SN Systems ProDG (SNR1) symbol & overlay extractor for PS2 CITH ELFs.

Both PAL (SLES_520.34) and NTSC PS2 builds of *The Cat in the Hat* ship a complete
SN Systems ProDG ``SNR1`` export table in ``.sndata`` containing every game and Sony
SDK function/global by original C symbol name, plus dynamically loaded ``.REL``
overlays (``MENUS/FRONTEND.REL``, ``MENUS/HUB.REL``).

This module parses ``.sndata`` and ``.REL`` files in pure Python (zero Ghidra
dependency) and emits:
  - ``functions.csv``: exact function boundaries for ``ps2_recomp`` (``ghidra_output``)
  - ``recomp.toml``:   clean ``ps2_recomp`` config with exact Sony SDK stub bindings
  - ``symbols.json``:  binary-neutral symbol map for CITH runtime & Co-op hooks
"""

from __future__ import annotations

import argparse
import json
import os
import re
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, Iterable, List, Optional, Set, Tuple


# Default runtime-handled Sony SDK / EE hardware prefixes & symbols to bind as stubs.
# Pure guest C library routines (malloc/free/stdio/string/math) are deliberately NOT
# stubbed so the game's own SN Systems libc heap/FILE structs stay 100% consistent in EE RAM.
STUB_PREFIXES = (
    "sceCd",
    "sceMc",
    "mce",
    "scePad",
    "sceGs",
    "sceDma",
    "sceSif",
    "isceSif",
    "sceSd",
    "sceFs",
    "sceOpen",
    "sceClose",
    "sceRead",
    "sceWrite",
    "sceLseek",
    "sceIoctl",
    "sceMpeg",
    "sceIpu",
    "sceVif1Pk",
    "sceGifPk",
    "sceVu0",
    "sceDevVif",
    "sceDevVu",
    "sceVpu0",
    "sceTty",
    "sceDeci2",
    "scePrintf",
    "sceResetttyinit",
    "sceSetBrokenLink",
    "sceSetPtm",
    "sceRpc",
    "sceSDC",
    "sceIDC",
)

EXTRA_STUB_NAMES = {
    "exit",
    "InitThread",
    "InitAlarm",
    "InitTLB",
    "iWakeupThread",
    "iRotateThreadReadyQueue",
}

# Underscore-prefixed aliases in .sndata whose ps2_call_list.h handler drops the leading '_'.
UNDERSCORE_STUB_ALIASES = {
    "_sceMpegFlush": "sceMpegFlush",
    "_sceVu0ecossin": "sceVu0ecossin",
    "_sceSDC": "sceSDC",
    "_sceIDC": "sceIDC",
    "_sceSifSendCmd": "sceSifSendCmd",
    "_sceSifCmdIntrHdlr": "sceSifCmdIntrHdlr",
    "_sceRpcGetFPacket": "sceRpcGetFPacket",
    "_sceRpcGetFPacket2": "sceRpcGetFPacket2",
    "_sceFsSemInit": "sceFsSemInit",
    "_sceSifLoadModuleBuffer": "sceSifLoadModuleBuffer",
    "_sceSifLoadModule": "sceSifLoadModule",
    "_sceSifLoadElfPart": "sceSifLoadElfPart",
}


@dataclass
class ElfSection:
    name: str
    addr: int
    offset: int
    size: int
    sh_type: int
    flags: int

    @property
    def is_exec(self) -> bool:
        return bool(self.flags & 0x4)

    @property
    def is_nobits(self) -> bool:
        return self.sh_type == 8


@dataclass
class Snr1Symbol:
    name: str
    va: int
    hash_val: int


@dataclass
class Ps2ElfInfo:
    path: Path
    entry: int
    sections: Dict[str, ElfSection]
    exports: List[Snr1Symbol]
    imports: List[Snr1Symbol]
    text_functions: List[Tuple[str, int, int]]  # (name, start, end)


@dataclass
class Snr1RelInfo:
    path: Path
    mod_name: str
    reloc_off: int
    reloc_cnt: int
    sym_off: int
    sym_cnt: int
    init_off: int
    fini_off: int
    file_size: int
    mem_size: int
    imports: List[Tuple[int, str]] = field(default_factory=list)
    exports: List[Tuple[int, str, int]] = field(default_factory=list)
    relocs: List[Tuple[int, int, int, int]] = field(default_factory=list)


def _read_cstr(buf: bytes, off: int) -> str:
    if off < 0 or off >= len(buf):
        return ""
    end = buf.find(b"\x00", off)
    if end < 0:
        end = len(buf)
    return buf[off:end].decode("ascii", "replace")


def parse_ps2_call_list(call_list_h: Path) -> Tuple[Set[str], Set[str]]:
    text = call_list_h.read_text(encoding="utf-8", errors="replace")
    before_stubs, rest = text.split("#define PS2_STUB_LIST", 1)
    stub_part = rest.split("#define PS2_TEST_HOOK_LIST", 1)[0]
    syscalls = set(re.findall(r"X\(([A-Za-z0-9_]+)\)", before_stubs))
    stubs = set(re.findall(r"X\(([A-Za-z0-9_]+)\)", stub_part))
    return syscalls, stubs


def parse_elf_snr1(elf_path: Path) -> Ps2ElfInfo:
    data = elf_path.read_bytes()
    if data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
        raise ValueError(f"{elf_path}: not a 32-bit little-endian ELF")

    e_entry = struct.unpack_from("<I", data, 24)[0]
    e_shoff = struct.unpack_from("<I", data, 32)[0]
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", data, 46)
    shstr_off = struct.unpack_from("<I", data, e_shoff + e_shstrndx * e_shentsize + 16)[0]

    sections: Dict[str, ElfSection] = {}
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size = struct.unpack_from(
            "<IIIIII", data, off
        )
        name = _read_cstr(data, shstr_off + sh_name)
        if name:
            sections[name] = ElfSection(name, sh_addr, sh_offset, sh_size, sh_type, sh_flags)

    def va_to_off(va: int) -> Optional[int]:
        for sec in sections.values():
            if not sec.is_nobits and sec.addr <= va < sec.addr + sec.size:
                return sec.offset + (va - sec.addr)
        return None

    def read_cstr_va(va: int) -> str:
        o = va_to_off(va)
        return _read_cstr(data, o) if o is not None else ""

    if ".sndata" not in sections:
        raise ValueError(f"{elf_path}: missing .sndata SNR1 section")

    snd = sections[".sndata"]
    magic, imp_va, imp_cnt, exp_va, exp_cnt = struct.unpack_from("<4sIIII", data, snd.offset)
    if magic != b"SNR1":
        raise ValueError(f"{elf_path}: .sndata magic is {magic!r}, expected b'SNR1'")

    imports: List[Snr1Symbol] = []
    io = va_to_off(imp_va)
    if io is not None:
        for i in range(imp_cnt):
            nva, sva, h = struct.unpack_from("<III", data, io + i * 12)
            name = read_cstr_va(nva)
            if name:
                imports.append(Snr1Symbol(name, sva, h))

    exports: List[Snr1Symbol] = []
    eo = va_to_off(exp_va)
    if eo is not None:
        for i in range(exp_cnt):
            nva, sva, h = struct.unpack_from("<III", data, eo + i * 12)
            name = read_cstr_va(nva)
            if name:
                exports.append(Snr1Symbol(name, sva, h))

    text = sections[".text"]
    text_start, text_end = text.addr, text.addr + text.size

    # Collect unique 4-byte-aligned function starts in .text.
    # Exclude linker-value symbols whose numeric values happen to land inside .text
    # (e.g. _stack_size = 0x100000).
    non_func_symbols = {"_stack_size", "_heap_size", "_stack", "_gp", "_ftext", "_etext"}
    by_va: Dict[int, str] = {}
    for sym in exports:
        if sym.name in non_func_symbols:
            continue
        if text_start <= sym.va < text_end and (sym.va & 3) == 0:
            prev = by_va.get(sym.va)
            if prev is None or (prev.startswith("_") and not sym.name.startswith("_")):
                by_va[sym.va] = sym.name

    # Also include EVERY direct JAL target in .text so unexported static helper
    # functions (such as SN Systems' internal snDllLoaded relocator helpers after
    # sceGsSyncPath) are never swallowed into a preceding stubbed SDK function.
    for off in range(0, text.size, 4):
        word = struct.unpack_from("<I", data, text.offset + off)[0]
        if (word >> 26) == 3:  # JAL
            tgt = ((text_start + off) & 0xF0000000) | ((word & 0x03FFFFFF) << 2)
            if text_start <= tgt < text_end and tgt not in by_va:
                by_va[tgt] = f"sub_{tgt:08X}"

    # Guarantee ELF entry point is present.
    if text_start <= e_entry < text_end and e_entry not in by_va:
        by_va[e_entry] = "_start"

    sorted_vas = sorted(by_va.keys())
    text_functions: List[Tuple[str, int, int]] = []
    for idx, start in enumerate(sorted_vas):
        end = sorted_vas[idx + 1] if idx + 1 < len(sorted_vas) else text_end
        text_functions.append((by_va[start], start, end))

    return Ps2ElfInfo(
        path=elf_path,
        entry=e_entry,
        sections=sections,
        exports=exports,
        imports=imports,
        text_functions=text_functions,
    )


def parse_rel_snr1(rel_path: Path) -> Snr1RelInfo:
    data = rel_path.read_bytes()
    if data[:4] != b"SNR1":
        raise ValueError(f"{rel_path}: not an SNR1 relocatable module")
    hdr = struct.unpack_from("<12I", data, 0)
    (
        _magic,
        reloc_off,
        reloc_cnt,
        sym_off,
        sym_cnt,
        modname_off,
        init_off,
        fini_off,
        file_size,
        _unk9,
        _align,
        mem_size,
    ) = hdr
    mod_name = _read_cstr(data, modname_off)

    imports: List[Tuple[int, str]] = []
    exports: List[Tuple[int, str, int]] = []
    for idx in range(sym_cnt):
        n_off, s_off, _h = struct.unpack_from("<III", data, sym_off + idx * 12)
        name = _read_cstr(data, n_off)
        if not name:
            continue
        if s_off == 0:
            imports.append((idx, name))
        else:
            exports.append((idx, name, s_off))

    relocs: List[Tuple[int, int, int, int]] = []
    for i in range(reloc_cnt):
        patch_off, info, addend = struct.unpack_from("<III", data, reloc_off + i * 12)
        r_type = info & 0xFF
        sym_idx = info >> 8
        relocs.append((patch_off, sym_idx, r_type, addend))

    return Snr1RelInfo(
        path=rel_path,
        mod_name=mod_name,
        reloc_off=reloc_off,
        reloc_cnt=reloc_cnt,
        sym_off=sym_off,
        sym_cnt=sym_cnt,
        init_off=init_off,
        fini_off=fini_off,
        file_size=file_size,
        mem_size=mem_size,
        imports=imports,
        exports=exports,
        relocs=relocs,
    )


# The EE side of libsdr (sceSdRemote*) is plain SIF RPC client code. The emulated IOP runs the disc's real
# SDRDRV/LIBSD modules, so lifting the game's own client lets FMV audio reach the SPU2 (AutoDMA block
# transfers). The runtime's stand-in only fakes transfer positions, which leaves the videos silent.
# (ps2_recomp also matches its call list by name; see the CSV renaming below.)
NEVER_STUB_NAMES = {
    "sceSdRemoteInit",
    "sceSdRemote",
    "sceSdTransToIOP",
    "sceSdCallBack",
}


def _should_stub_symbol(name: str, known_handlers: Set[str]) -> Optional[str]:
    handler = UNDERSCORE_STUB_ALIASES.get(name, name)
    if handler not in known_handlers or handler in NEVER_STUB_NAMES:
        return None
    if handler in EXTRA_STUB_NAMES:
        return handler
    for pref in STUB_PREFIXES:
        if handler.startswith(pref):
            return handler
    return None


def _sanitize_csv_name(name: str) -> str:
    return re.sub(r"[^A-Za-z0-9_]", "_", name)


def generate_recomp_inputs(
    elf_path: Path,
    out_dir: Path,
    recomp_out_dir: Path,
    call_list_h: Path,
    single_file: bool = False,
) -> Dict[str, object]:
    info = parse_elf_snr1(elf_path)
    syscalls, stubs = parse_ps2_call_list(call_list_h)
    known_handlers = syscalls | stubs

    out_dir.mkdir(parents=True, exist_ok=True)
    recomp_out_dir.mkdir(parents=True, exist_ok=True)

    csv_path = out_dir / "functions.csv"
    toml_path = out_dir / "recomp.toml"
    sym_path = out_dir / "symbols.json"

    # 1. Emit Ghidra-compatible CSV map for ps2_recomp.
    # Include Newlib's unexported static eofread() right before sscanf() so indirect
    # FILE._read calls from sscanf() resolve directly in fresh builds too.
    eofread_va = detect_eofread_va(info)
    text_funcs = list(info.text_functions)
    if eofread_va and all(start != eofread_va for _, start, _ in text_funcs):
        adjusted: List[Tuple[str, int, int]] = []
        inserted = False
        for raw_name, start, end in text_funcs:
            if not inserted and start < eofread_va < end:
                adjusted.append((raw_name, start, eofread_va))
                adjusted.append(("__cith_newlib_eofread", eofread_va, eofread_va + 8))
                if eofread_va + 8 < end:
                    adjusted.append((f"{raw_name}_tail", eofread_va + 8, end))
                inserted = True
            else:
                adjusted.append((raw_name, start, end))
        if not inserted:
            adjusted.append(("__cith_newlib_eofread", eofread_va, eofread_va + 8))
            adjusted.sort(key=lambda item: item[1])
        text_funcs = adjusted

    # Ensure unique C identifiers in CSV just in case.
    seen_names: Dict[str, int] = {}
    csv_lines = ["Name,Start,End,Size"]
    stub_entries: List[str] = []
    stub_map: Dict[str, int] = {}

    for raw_name, start, end in text_funcs:
        cname = _sanitize_csv_name(raw_name)
        if raw_name in NEVER_STUB_NAMES:
            # ps2_recomp binds every name its runtime call list knows to the stand-in, so give the lifted
            # body a name of its own.
            cname = f"cith_lifted_{cname}"
        if cname in seen_names:
            seen_names[cname] += 1
            cname = f"{cname}_{seen_names[cname]}"
        else:
            seen_names[cname] = 1
        size = end - start
        csv_lines.append(f"{cname},0x{start:08X},0x{end:08X},0x{size:X}")

        handler = _should_stub_symbol(raw_name, known_handlers)
        if handler is not None:
            stub_entries.append(f"{handler}@0x{start:08X}")
            stub_map[f"{handler}@0x{start:08X}"] = start

    csv_path.write_text("\n".join(csv_lines) + "\n", encoding="utf-8")

    # 2. Emit clean ps2_recomp TOML config.
    def _esc(p: Path) -> str:
        return str(p.resolve()).replace("\\", "/")

    toml_lines = [
        f"# Auto-generated PS2Recomp configuration for {elf_path.name}",
        "# Generated from embedded SN Systems ProDG SNR1 symbol table (.sndata)",
        "",
        "[general]",
        f'input = "{_esc(elf_path)}"',
        f'ghidra_output = "{_esc(csv_path)}"',
        f'output = "{_esc(recomp_out_dir)}/"',
        f"single_file_output = {'true' if single_file else 'false'}",
        "",
        "# Let ps2_recomp dispatch SYSCALL instructions directly; patch COP0/CACHE",
        "patch_syscalls = false",
        "patch_cop0 = true",
        "patch_cache = true",
        "# ctx->pc only where runtime code reads it; static jal via callGuestDirect (both ignored by older ps2_recomp)",
        "lean_pc = true",
        "direct_calls = true",
        f"reg_cache = {'false' if os.environ.get('CITH_PS2_NO_REGCACHE') == '1' else 'true'}",
        "",
        "stubs = [",
    ]
    for entry in stub_entries:
        toml_lines.append(f'  "{entry}",')
    toml_lines.extend([
        "]",
        "",
        "skip = []",
        "",
    ])
    toml_path.write_text("\n".join(toml_lines), encoding="utf-8")

    # 3. Emit canonical symbols.json for CITH runtime & Co-op hooks.
    sym_payload = {
        "elf": elf_path.name,
        "entry": f"0x{info.entry:08X}",
        "sections": {
            name: {
                "addr": f"0x{sec.addr:08X}",
                "size": f"0x{sec.size:X}",
                "exec": sec.is_exec,
            }
            for name, sec in info.sections.items()
        },
        "function_count": len(info.text_functions),
        "stub_count": len(stub_entries),
        "exports": {sym.name: f"0x{sym.va:08X}" for sym in info.exports},
        "imports": [sym.name for sym in info.imports],
    }
    sym_path.write_text(json.dumps(sym_payload, indent=2) + "\n", encoding="utf-8")

    # 4. Emit binary-neutral C/C++ address headers resolved strictly by .sndata symbol name.
    addrs_h, target_h = emit_ps2_cith_headers(info, out_dir)

    return {
        "csv": str(csv_path),
        "toml": str(toml_path),
        "symbols": str(sym_path),
        "ps2_addrs_h": str(addrs_h),
        "cith_target_addrs_h": str(target_h),
        "functions": len(info.text_functions),
        "stubs": len(stub_entries),
        "exports": len(info.exports),
        "imports": len(info.imports),
    }


def detect_eofread_va(info: Ps2ElfInfo) -> int:
    """Detect Newlib's static int eofread() immediately preceding sscanf() binary-neutrally."""
    exports = {s.name: s.va for s in info.exports}
    sscanf_va = exports.get("sscanf", 0)
    text_sec = info.sections.get(".text")
    if sscanf_va and text_sec and sscanf_va - 8 >= text_sec.addr:
        elf_bytes = info.path.read_bytes()
        probe_off = text_sec.offset + ((sscanf_va - 8) - text_sec.addr)
        if probe_off + 8 <= len(elf_bytes):
            w0, w1 = struct.unpack_from("<II", elf_bytes, probe_off)
            if w0 == 0x03E00008 and w1 in (0x0000102D, 0x00001021, 0x24020000):
                return sscanf_va - 8
    return 0


def detect_hi_lo_data_va(info: Ps2ElfInfo, func_name: str, max_insns: int = 64) -> int:
    """First `lui rX, hi` + `addiu|lw rY, lo(rX)` pair in a named function: the address of a static
    the function works on. Binary-neutral for data the ELF exports no symbol for."""
    exports = {s.name: s.va for s in info.exports}
    va = exports.get(func_name, 0)
    text_sec = info.sections.get(".text")
    if not va or not text_sec or va < text_sec.addr:
        return 0
    elf_bytes = info.path.read_bytes()
    off = text_sec.offset + (va - text_sec.addr)
    his: Dict[int, int] = {}
    for i in range(max_insns):
        if off + 4 * (i + 1) > len(elf_bytes):
            break
        (w,) = struct.unpack_from("<I", elf_bytes, off + 4 * i)
        op, rs, rt, imm = w >> 26, (w >> 21) & 31, (w >> 16) & 31, w & 0xFFFF
        if op == 0x0F:  # lui
            his[rt] = imm << 16
        elif op in (0x09, 0x23) and rs in his:  # addiu / lw
            simm = imm - 0x10000 if imm & 0x8000 else imm
            return (his[rs] + simm) & 0xFFFFFFFF
    return 0


def emit_ps2_cith_headers(info: Ps2ElfInfo, out_dir: Path) -> Tuple[Path, Path]:
    """Emit binary-neutral CITH PS2 override & CithTargetSymbols headers from .sndata exports."""
    exports = {s.name: s.va for s in info.exports}

    def sym(name: str) -> int:
        return exports.get(name, 0)

    serial = info.path.name.upper()
    is_ntsc = serial.startswith(("SLUS", "SCUS", "SLPM", "SLPS"))
    target_enum = "CITH_TARGET_PS2_NTSC" if is_ntsc else "CITH_TARGET_PS2_PAL"
    target_str = "ps2-ntsc" if is_ntsc else "ps2-pal"

    override_names = (
        "IO_LoadFilePermIfTrue",
        "IOMTM_InitFastload",
        "IOMTM_uselib",
        "FMV_PlayFullScreen",
        "FMV_PlayFullScreenQuit",
        "FMV_PlayExclusive",
        # Native movie player (cith_ps2_fmv.cpp) behind FMV_PlayExclusive.
        "FMV_Play",
        "FMV_Render",
        "fmv_playpss_close",
        "sceMpegIsEnd",
        "GetDisplayAddress",
        "FMV_SUBTITLE_Startframe",
        "FMV_SUBTITLE_IDS",
        "LVLLOAD_Loading",
        "MAIN_uCurLevel",
        "LEVELEXIT_uRequestedLevel",
        "LVLEXIT_nRequestedLevelSection",
        "LEVELEXIT_eExitState",
        "LVLEXIT_PollExitState",
        "LVLEXIT_LevelExitControl",
        "LVLEXIT_ExitBonusLevel",
        "LVLEXIT_GotRealCrystal",
        "LVLEXIT_BonusFinished",
        "LVLEXIT_PlayerWonBonus",
        "LVLEXIT_CompletedExtraLevel",
        "BLITQ_GetTextureFromIndex",
        "BLIT_GetTextureAddress",
        "FMV_UploadTexture",
        "BLIT_SetBigTexture",
        "BLIT_UploadTextureViaVIF1Mark",
        "big_texture",
        "finished_upload_of_big_texture",
        "nTextureInfo",
        "PLAYER_Update",
        "PLAYER_PreUpdate",
        "PLAYER_Render",
        "PLAYER_KillPlayer",
        "PLAYER_KillPlayer_IMMEDIATE",
        "PLAYER_HurtPlayer",
        "PLAYER_HurtPlayer_NO_INVULNERABLE",
        "PLAYER_HurtInBonusLevel",
        "PLAYER_MonitorHealth",
        # Co-op rescue bubble: block the stock falling-death state and float the downed Cat.
        "DYNAM_Update",
        "DYNAM_PollDeathHeight",
        "DYNAM_SoftResetPlayer",
        "HULLCOL_DoPlayerCollision",
        "HULLCOL_DoPlayerSwitchCollision",
        "PLAYERPATH_AdvancePositionPlayer",
        "DYNAMANIM_RequestAction",
        "HULLCOL_DoPlayerSwitchCollisionOnly",
        "HULLCOL_DoSimplePlayerSwitchCollision",
        "GOOBALLOON_Update",
        "GOOBALLOON_TriggerTimer",
        "MOVEDEVICE_CheckCollision",
        "MOVEDEVICE_pCollidedWith",
        "DYNAMJUMP_bMidAirJumpAvailable",
        "ROCKET_CheckCollision",
        "HOOKLINE_CheckCollision",
        "PLAYERPATH_SetupInformation",
        "TELEPORTER_PollForUseRequest",
        "TELEPORTER_Update",
        "DYNAM_bIgnorePad",
        "TELEPORTER_bActive",
        "DYNAM_bfFlags",
        "COLSWITCH_TriggerByPlayer",
        "LEVEL_SetPathTag",
        "LEVEL_PathTag",
        "CAMERA_CurrentCamSwitch",
        "DYNAMSTATE_pFSM",
        "Player",
        "PLAYER_Hat_ad",
        "PLAYER_Umbrella_ad",
        "PLAYER_mHatRender",
        "PLAYER_UmbrellaMatrix",
        "PLAYER_bDontAllowPlayerToDie",
        "PLAYER_bInfiniteLives",
        "PLAYER_bDontAllowPlayerHurt",
        "PLAYER_bDontAllowPlayerHit",
        "PLAYER_bUseAlternateRenderMatrix",
        "PLAYER_AlternateOriPos",
        "PLAYER_facingForward",
        "PLAYERPATH_nStartPoint",
        "PLAYERPATH_pStartPoints",
        "PLAYERPATH_pData",
        "PLAYERPATH_GetStartPoint",
        "PLAYERPATH_InitialiseAtStartOfPath",
        "PLAYERPATH_uSection",
        "DYNAM_MovePlayerOnPath",
        "PLAYERBUBBLE_Bubble",
        "PLAYERBUBBLE_Update",
        "PLAYERBUBBLE_Render",
        "DYNAMBUBBLE_BurstBubble",
        "ANIM_Render",
        "LEVEL_nActiveSection",
        "LEVEL_IsBonus",
        "LEVEL_Level",
        "LEVEL_Init",
        "LEVEL_bAllRegionsOn",
        "CAMERA_data",
        "LEVEL_pActiveLevelSection",
        "mMatrixWorldToScreen",
        "COMMS_Update",
        "COMMS_Render",
        "COMMS_Hud",
        "COMMS_Queue",
        "COMMS_QueueData",
        "COMMS_GetState",
        "COMMS_Teletyper",
        "COMMS_bIsFishBowl",
        "FISH_pLiveList",
        "FISH_pDeadList",
        "FISH_pActiveFish",
        "FISH_Update",
        "FISH_eActiveState",
        "PAUSEMENU_BuildMenu",
        "PAUSEMENU_Menus",
        "PAUSEMENU_MainItems",
        "PAUSEMENU_OptItems",
        "PAUSEMENU_HandleMenu",
        "PAUSEMENU_Render",
        "PAUSEMENU_RenderSimple",
        "PAUSEMENU_Handler",
        "PAUSEMENU_OptionsInit",
        "PAUSEMENU_OptionsExit",
        "PAUSEMENU_ScreenAlignInit",
        "PAUSEMENU_ScreenAlignHandler",
        "PAUSEMENU_ScreenAlignRender",
        "PAUSEMENU_ScreenAlignExit",
        "PAUSEMENU_SoundInit",
        "PAUSEMENU_SoundExit",
        "PAUSEMENU_SoundItems",
        "PAUSEMENU_PlayAcceptSFX",
        "PAUSEMENU_PlayCancelSFX",
        "PAUSEMENU_PlayMenuMoveSFX",
        "PAUSEMENU_QuitHandler",
        "GAMESTATE_pFSM",
        "GAMESTATE_Poll",
        "GAMESTATE_PauseInit",
        "GAMESTATE_PauseExit",
        "PAUSEMENU_ReturnGameState",
        "main",
        "EFFECTS_StartFadeToWhite",
        "AUDIO_FadeDown",
        "AUDIO_ResumeAfterPauseMenu",
        "UPDATE_MenuUpdate",
        "MENU_pActiveMenu",
        "MENU_Update",
        "MENU_Render",
        "MENU_RenderFade",
        "STRING_ClearBuffer",
        "STRING_AddString",
        "STRING_AddStringEx",
        "STRING_AddShadowString",
        "STRING_GetStringWidth",
        "STRING_RenderStrings",
        "STRING_RenderString",
        "STRING_Buffer",
        "STRING_Format",
        "FONT_FontStyle",
        "LANGSEL_SelectLanguage",
        "LANGSEL_Exit",
        "LANGSEL_uLanguage",
        "LANGUAGE_Set",
        "LANGUAGE_Current",
        "AUDIO_LanguageInit",
        "AUDIO_Initialise",
        "AUDIO_SetUserVolume",
        "AUDIO_GetUserVolume",
        "AUDIO_UserSetVolume",
        "AUDIO_Volume",
        "AUDIO_FadeUpToUserValues",
        "MTRX_C_MakeFrustum",
        "mMatrixViewToScreen",
        "mMatrixViewToInnerClip",
        "CAMERA_mClipMatrix",
        "HUD_SetupOrthoMatrix",
        "HUD_SetupAnimRenderState",
        "HUD_SetupSpriteRenderState",
        "HUD_RenderItemStandard",
        "HUD_RenderSprite",
        "PAUSEMENU_pGalleryFnRender",
        "SCRIPTS_PlayScriptNamed",
        "SCRIPTS_GatewayLeaveSection",
        "SAVEGAME_SelectSaveSlot",
        "SAVEGAME_MESSAGE_Y",
        "SAVEGAME_RenderContinue",
        "SAVEGAME_RenderFormat",
        "SAVEGAME_RenderSave",
        "SAVEGAME_RenderSelect",
        "SAVEGAME_RenderYes",
        "SAVEGAME_RenderBack",
        "SAVEGAME_RenderCancel",
        "SAVEGAME_RenderNo",
        "HUD_RenderString",
        "HUDPICKUP_RenderEmitter",
        "HUDPICKUP_pBuffer",
        "MAINHUD_Items",
        "MAINHUD_RenderText",
        "MAINHUD_Hud",
        "MAINHUD_uMagicCollected",
        "MAINHUD_uMagicCollectedLast",
        "MAINHUD_uTotalMagic",
        "MAINHUD_uKeysCollected",
        "MAINHUD_uKeysCollectedLast",
        "MAINHUD_uClappersCollected",
        "MAINHUD_uClappersCollectedLast",
        "MAINHUD_uTotalClappers",
        "MAINHUD_UpdateMagicHud",
        "MAINHUD_UpdateItemKeys",
        "VU1OBJECT_UploadPrograms",
        "VU1OBJECT_UploadMatrixConcat3",
        "VU1OBJECT_UploadProjectionMatrix",
        "mMatrixWorldToInnerClip",
        "mMatrixWorldToClip",
        "TIMER_clock",
        "LSTRINGS_GetStringWithDefine",
        "SAVEGAME_CurrentState",
        "savegamedata",
        "snapshot",
        "SAVEGAME_EntityData_AtStartOfLevel",
        "SAVEGAME_SelectedSlot",
        "SAVEGAME_bHasSavedToMemory",
        "SAVEGAME_ChangeState",
        "SAVEGAME_CalculateMaindataTotals",
        "SAVEGAME_SetupNonLevelGameDataFromMemory",
        "SAVEGAME_SetupLevelGameDataFromMemory",
        "SAVEGAME_SetupLevelSaveData",
        "SAVEGAME_SetupNonLevelSaveData",
        "SAVEGAME_CreateRestartPointSnapshot",
        "SAVEGAME_ResetToRestartPointSnapshot",
        "SAVEGAME_SetRestartPoint",
        "SAVEGAME_GetRestartPoint",
        "SAVEGAME_InitLoadedTree",
        "SAVEGAME_IsBossDefeated",
        "SAVEGAME_SetBossDefeated",
        "SAVEGAME_FileInfo",
        "SAVEGAME_AllSlotsMainData",
        "SAVEGAME_LevelCITHData_AtStartOfLevel",
        "SAVEGAME_uLevelQuinnIsInAtStartOfLevel",
        "UPDATE_WorldUpdateBeforePlayer",
        "RENDER_MainRender",
        "RENDER_Sprites",
        "FRACTAL_LIGHTENING_Render",
        "CAMERA_WorldToCameraMatrix",
        "CAMERA_ActualCamPos",
        "mMatrixViewToClip",
        "ANIM_RenderListItem",
        "MODEL_Render",
        "ANIM_ReallyRender",
        "ANIM_SetTime",
        "ANIM_CalculateBoneMatrix",
        "ANIM_GetMarker",
        "MTRX_C_Concat",
        "SPDMA_StartDMA",
        "STRING_SetupFont",
        "BLIT_UploadBigTextureSPDMA",
        "BLIT_FindTextureByName",
        "PLAYER_ae",
        "PLAYER_Hookup",
        "PLAYER_UmbrellaAIDstAnims",
        "PICKUP_pLiveList",
        "PICKUP_pDeadList",
        "PICKUP_Collect",
        "PICKUP_Create",
        "PICKUP_Collect_Restart",
        "PICKUP_Update",
        "PICKUP_SaveEntityInfo",
        "PICKUP_MovingPickups",
        "PICKUP_CollectedPickups",
        "PICKUP_AmountOfMagicInLevels",
        "PICKUP_AmountOfClapperBoardsInLevels",
        "CONTAINER_pLiveList",
        "CONTAINER_pDeadList",
        "CONTAINER_Open",
        "CONTAINER_ProcessModifiers",
        "CONTAINER_Update",
        "CONTAINER_SaveEntityInfo",
        "BOXBREAK_Trigger",
        "BOXBREAK_Update",
        "BOXBREAK_pBuffer",
        "KEY_pLiveList",
        "KEY_pDeadList",
        "KEY_pKeyInDoor",
        "KEY_pKeyPickup",
        "KEY_Update",
        "KEY_ToDoor",
        "KEY_bRaiseHat",
        "LVLEXITDOOR_Lists",
        "LVLEXITDOOR_DeadList",
        "LVLEXITDOOR_BonusWorldDoor",
        "LVLEXITDOOR_LevelExitDoor",
        "LVLEXITDOOR_Update",
        "SCRIPTS_LevelLeave",
        "LVLDATA_uLevelProgression",
        "LVLEXITDOOR_StartExit",
        "LVLEXITDOOR_bTextDisplayed",
        "LVLEXITDOOR_bRenderBonusText",
        "LVLEXITDOOR_LoadBonusLevel",
        "ENEMY_pLiveList",
        "ENEMY_pDeadList",
        "ENEMY_Create",
        "ENEMY_Update",
        "ENEMY_KillEnemy",
        "BOSS_HideEnemies",
        "ENEMY_CollectEnemy",
        "ENEMY_pQuinn",
        "ENEMY_bQuinnScriptRun",
        "ENEMY_pBubbleAD",
        "THING_Create",
        "THING_Update",
        "QUINN_Create",
        "QUINN_Update",
        "CREATION_PlaceObjects",
        "CREATION_pObjectEntries",
        "WEAPONS_pList",
        "WEAPONS_uNumWeapons",
        "WEAPONS_uWeaponsAlive",
        "WEAPONS_Update",
        "PLAYERWEAPON_Update",
        "PLAYERWEAPON_FireWeapon",
        "PLAYERWEAPON_TriggerCaptureBubble",
        "PLAYERWEAPON_UpdateCaptureBubbles",
        "PLAYERWEAPON_HandleCaptureBubbleCollisions",
        "PLAYERWEAPON_UpdatePickups",
        "PLAYERWEAPON_CaptureBubbles",
        "PLAYERWEAPON_EnemyPickups",
        "PLAYERWEAPON_CollectedEnemy",
        "PLAYERWEAPON_FiredBubbles",
        "PLAYERWEAPON_PopBubbles",
        "PLAYERWEAPON_bFiring",
        "PLAYERWEAPON_bCaptureMode",
        "PLAYERWEAPON_bBubblesActive",
        "GOONAMITE_pLiveList",
        "GOONAMITE_pDeadList",
        "GOONAMITE_Update",
        "GOONAMITE_Detonate",
        "GOOBOOM_pLiveList",
        "GOOBOOM_pDeadList",
        "GOOBOOM_Update",
        "GOOBALLOON_pLiveList",
        "GOOBALLOON_pDeadList",
        "GOOBALLOON_Update",
        "OBJINT_pLiveList",
        "OBJINT_uCountItems",
        "OBJINT_UpdateGooDispenser",
        "PLATFORM_pList",
        "PLATFORM_pPlatformPlayerOn",
        "PLATFORM_pLastPlatformPlayerOn",
        "PLATFORM_UpdatePlatforms",
        "PLATFORM_UpdateCrumble",
        "PLATFORM_UpdateRotate",
        "PLATFORM_TurnOff",
        "PLATFORM_fCrumbleTime",
        "PLATFORM_fCrumbleRespawnTime",
        "SWITCH_Lists",
        "SWITCH_DeadList",
        "SWITCH_Update",
        "SWITCH_TurnOn",
        "SWITCH_TurnOff",
        "BUTTSWITCH_Trigger",
        "WALLSWITCH_Trigger",
        "COLSWITCH_TriggerCallback",
        "BOSS_Init",
        "BOSS_UpdateEx",
        "BOSS_RequestState",
        "BOSS_RenderBossHud",
        "BOSS_RenderBossHealth",
        "BOSS_pController",
        "BOSS_pStates",
        "BOSS_pActiveState",
        "BOSS_uHitCount",
        "BOSS_Boss",
        "BOSS_BossFlap",
        "BOSS_Quinn",
        "BOSS_CrabLock",
        "BOSS_pHealthContainer",
        "BOSS_pHealthPickup",
        "BOSS_fTimer",
        "BOSS_fMaxTimer",
        "BOSS_COOKER_Update",
        "BOSS_TOYBOX_Update",
        "BOSS_TV_Update",
        "ENTITYLINK_AddToList",
        "ENTITYLINK_RemoveFromList",
        "ENTITYLINK_SwapBetweenLists",
        "OBJTREEREND_AddEntity",
        "OBJTREEREND_RemoveEntityFromTree",
        "OBJTREEREND_UpdateEntity",
        "OBJTREECOL_AddEntity",
        "OBJTREECOL_RemoveEntityFromTree",
        "OBJTREECOL_UpdateEntity",
        "PAD_CheckButtonState",
        "PAD_GetAnalogXY",
        "PAD_Update",
        "PAD_Data",
        "CLOCK_VirtualWorldTimer",
        "CLOCK_RealWorldTimer",
        "RETRYBONUS_Init",
        "RETRYBONUS_PreviousState",
        "MGHUD1_Hud",
        "MGHUD1_Items",
        "sscanf",
        "CAMERA_Camera",
        "PLAYER_InitHealthData",
        "PLAYERBUBBLE_Activate",
        "PLAYERBUBBLE_Pop",
        "PLAYERBUBBLE_Reset",
        "PLAYERBUBBLE_RenderPlasmaBubble",
        "PLAYERBUBBLE_fCamFaceOffset",
        "PLAYERWEAPON_Render",
        "PLAYERWEAPON_RenderBubbles",
        "PLAYERWEAPON_TriggerPickup",
        "PLAYERWEAPON_IsEntityCaptured",
        "PLAYERWEAPON_TriggerPickupFromGooBoomDispenser",
        "PLAYERWEAPON_KillCollectedEnemiesAndPickups",
        "PLAYERWEAPON_KillCapturedParticlesForBubble",
        "PLAYERWEAPON_TriggerPopBubbles",
        "PLAYERWEAPON_TriggerPopBubblesFromUmbrella",
        "PLAYERWEAPON_UpdateCollectedEnemy",
        "PLAYERWEAPON_UpdateFiredEnemies",
        "PLAYERWEAPON_pShotBubbleTexture",
        "PLAYERWEAPON_fWobbleCos",
        "PLAYERWEAPON_fWobbleSin",
        "PLAYERWEAPON_fBubbleOffsetY",
        "BLIT_UploadTextureSPDMA",
        "SPDMA_StartIfFreeLessThanQW",
        "SPDMA_pCurrent",
        "VU1EX_UploadPrograms",
        "VU1EX_UploadMatrix4",
        "VU1COMMON_uGSPrimitive",
        "RENDERCONTEXT_uCurrentContext",
        "nDisplayInfo",
        "SHADOW_Render",
        "ANIM_RestoreFromShadowRenderTarget",
        "SAVEGAME_Update",
        "PICKUP_uMagicValues",
        "PICKUP_Collect_Life",
        "PICKUP_Collect_Magic",
        "PICKUP_Collect_KeyEx",
        "PICKUP_Collect_BonusCrystal",
        "PICKUP_Collect_ClapperBoard",
        "PICKUP_SetEntityInfoFromSavedata",
        "CONTAINER_SetEntityInfoFromSavedata",
        "OBJINT_HandleWeaponCollision",
        "SAVEGAME_PutKeyInDoor",
        "SAVEGAME_GiveKeyToCat",
        "SAVEGAME_Init",
        "SAVEGAME_InitialScreen",
        "LVLLOAD_LoadWithFloatingCat",
        "MAINHUD_RenderItemLives",
        "MAINHUD_UpdateItemClapper",
        "ANIM_ChangeAnimNow",
        "ANIM_RequestAction",
        "ANIM_QueueNextAnim",
        "SWITCH_Create",
        "SWITCH_TriggerListContents",
        "SWITCH_SetEntityInfoFromSavedata",
        "CAMCS_bActive",
        "CAMCS_pCameras",
        "CAMCS_ppTriggerListContents",
        "CAMCS_uNumTriggerListContents",
        "CAMCS_DoStateHold",
        "LVLLOAD_LoadLevel",
        "LEVEL_InitialiseLevelSection",
        "SAVEGAME_pStartPoint",
        "BUTTSWITCH_TurnOff",
        "WALLSWITCH_TurnOff",
        "SAVEGAME_GetKeysHeldByCatBitfield",
        "SAVEGAME_GetKeysInBonusDoorBitfield",
        "THING_Hit",
        "LVLEXITDOOR_TransferKeyToDoor",
        "PICKUP_pMovingList",
        "PICKUP_UpdateMovingPickups",
        "QUINN_TriggerCutscene",
        "COMMS_FadePolyData",
        "COMMS_UpdateFadePolyPos",
        "COMMS_GetNumTextLines",
        "COMMS_GetLine",
        "VRAM_GetScreenDimensions",
        "LSTRINGS_uNumberOfTextBlocks",
        "LSTRINGS_BlockList",
        "LSTRINGS_GetStringFromBlock",
        "HUB_ACTOR_CLIP_X",
        "PLAYERWEAPON_HandleEnemyPickupCollisions",
        "PLAYERWEAPON_HandleFiring",
        "GOOBOOM_DestroyOnHitByPlayerWeapon",
        "PLATFORM_Create",
        "PLATFORM_UpdateNormal",
        "PLATFORM_UpdateIntelligent",
        "OBJECTPATH_UpdatePathFollower",
        "OBJEMIT_FollowPath",
        "OBJEMIT_HitPathPoint",
        "OBJEMIT_Create",
        "OBJEMIT_Update",
        "OBJEMIT_BeginEmitting",
        "OBJEMIT_CeaseEmitting",
        "OBJGEN_Create",
        "OBJGEN_Update",
        "OBJINT_Create",
        "OBJINT_Update",
        "OBJSCRIPT_HandleScript",
        "OBJSCRIPT_GetEmitTime",
        "OBJSCRIPT_InitialiseScriptedObject",
        "OBJSCRIPT_VerifyScript",
        "FLOORGRID_SwitchSmoke",
        "FLOORGRID_SwitchFire",
        "FLOORGRID_SwitchSmokeWarning",
        "FLOORGRID_Update",
        "SWITCH_ProcessModifiers",
        "UPDATE_PlayerUpdateCollisionAndPlayerDependentUpdate",
        "UPDATE_Part2",
        "ANIM_Update",
        "ANIM_QueueNextAnimBlended",
        "PATH_SetTargetPoint",
        "ROAMER_Update",
        "BOUNCER_Update",
        "ENEMY_RequestAction",
        "SHOOTER_Update",
        "SNAIL_Update",
        "SHOOTER_FireWeapon",
        "DROPPER_FireWeapon",
        "SNAIL_CreateWeaponParticleEffect",
        "THROWER_FireWeapon",
        "WEAPONS_Create",
        "AUDIO_PlaySFXPoint",
        "LVLWATER_UpdateRiseInfo",
        "LVLWATER_uStatus",
        "PICKUP_Collect_BonusCrystalGhost",
        "RETRYBONUS_Update",
        "MAIN_bExitLevel",
        "MAIN_bExitSection",
        "DO_DEMO",
        "SCRIPTS_Update",
        "SCRIPTS_UpdateCamera",
        "SCRIPTS_ScriptSlots",
        "AnimScripts",
        "PLAYER_InitForLevelBeforeScript",
        "PLAYER_InitForLevelAfterScript",
        "SCRIPTS_eCameraType",
        "SCRIPTS_fCamSlerpStartTime",
        "SCRIPTS_fCamSlerpDuration",
        "LVLEXIT_PlayerWonBonus",
        "LVLEXIT_BonusFinished",
        # Phase 4: shared pal-boss.c + pal-boss-supply.c
        "BOSS_IncrementTargetAngle",
        "BOSS_SetToFaceTargetAngle",
        "BOSS_WEAPON_UpdateLasers",
        "BOSS_WEAPON_TriggerLasers",
        "BOSS_WEAPON_UpdatePlayerWeapon",
        "BOSS_TV_UpdateStatePhase1Throw",
        "BOSS_TOYBOX_UpdateStatePhase1Throw",
        "BOSS_COOKER_UpdateStatePhase2Fire",
        "BOSS_TV_CrabLockHit",
        "BOSS_COOKER_CrabLockHit",
        "BOSS_TOYBOX_CrabLockHit",
        "BOSS_TV_UpdateStatePhase2Charge",
        "BOSS_TV_UpdateStatePhase2Fire",
        "BOSS_TV_UpdateStatePhase2Wait",
        "BOSS_TV_UpdateStateIntro",
        "BOSS_COOKER_UpdateStateIntro",
        "BOSS_TOYBOX_UpdateStateIntro",
        "BOSS_TV_InitStateBeaten",
        "BOSS_COOKER_InitStateBeaten",
        "BOSS_TOYBOX_InitStateBeaten",
        "BOSS_UpdateHealthContainer",
        "AUDIO_DestroySFXInstance",
        "COMMS_UpdateTeletyping",
        "BOSS_uNumStates",
        "BOSS_fTargetAngle",
        "BOSS_fTurnDirection",
        "BOSS_bRenderCrablock",
        "BOSS_bArcActive",
        "BOSS_vOrigin",
        "BOSS_HealthContainerController",
        "BOSS_WeaponLaser",
        "BOSS_WeaponMortar",
        "BOSS_TV_uRingCount",
        "BOSS_TV_fSpinRate",
        "BOSS_COOKER_bMortarsGoLeft",
        "BOSS_COOKER_uNumMortarRounds",
        "BOSS_COOKER_uNumMortars",
        "BOSS_WEAPON_fMortarAngle",
        "BOSS_WEAPON_bSpawnStunnedParrot",
        "BOSS_WEAPON_fDamagedParticleTimer",
        "randseed",
        "MARKER_List",
        # Phase 5A: binary-neutral UI / capture / pad symbols
        "PADCAPTURE_uStatus",
        "PAD_LastData",
        # Bonus spectator camera, guest auto-save skip, rocket/zipline mount sync
        "CAMERA_GenerateMatrix",
        "RENDER_BuildMatrices",
        "SAVEGAME_CalculatePercentageComplete",
        "SAVEGAME_bAlwaysShowCompletionCutscene",
        "ROCKET_pActiveRocket",
        "ROCKET_Lists",
        "HOOKLINE_pHeldHookLine",
        "HOOKLINE_pLiveList",
        # Synchronous sceSifCallRpc end-callback dispatch during nested host-to-guest calls
        "sceSifCallRpc",
    )

    frontend_names = (
        "FRONTEND_BuildMenu",
        "FRONTEND_Menus",
        "FRONTEND_ShowingItems",
        "FRONTEND_OptItems",
        "FRONTEND_InitMenu",
        "FRONTEND_MenuHandler",
        "FRONTEND_HandleMenu",
        "FRONTEND_RenderMenu",
        "FRONTEND_RenderSimple",
        "FRONTEND_Render",
        "FRONTEND_Update",
        "FRONTEND_StartInit",
        "FRONTEND_StartUpdate",
        "FRONTEND_StartRender",
        "FRONTEND_OptionsExit",
        "FRONTEND_ScreenAlignInit",
        "FRONTEND_ScreenAlignHandler",
        "FRONTEND_ScreenAlignRender",
        "FRONTEND_ScreenAlignExit",
        "FRONTEND_SoundInit",
        "FRONTEND_SoundExit",
        "FRONTEND_SoundItems",
        "FRONTEND_InitTrailerMenu",
        "FRONTEND_MenuHandlerTrailer",
        "FRONTEND_RenderMenuTrailer",
        "FRONTEND_ExitTrailerMenu",
        "FRONTEND_NewGameClick",
        "FRONTEND_LoadGameClick",
        "FRONTEND_RenderLoadMenu",
        "FRONTEND_LoadGameUpdate",
        "FRONTEND_UpdateLoadState",
        "FRONTEND_StartGameItems",
        "FRONTEND_LoadGameItems",
        "FRONTEND_LoadState",
    )
    frontend_exports: Dict[str, int] = {}
    elf_dir = info.path.parent
    for cand in (
        elf_dir / "MENUS" / "FRONTEND.REL",
        elf_dir / "OVERLAYS" / "FRONTEND.REL",
        elf_dir / "FRONTEND.REL",
    ):
        if cand.is_file():
            try:
                rel_info = parse_rel_snr1(cand)
                for _sid, rname, roff in rel_info.exports:
                    frontend_exports[rname] = 0x01E00000 + roff
            except Exception:
                pass
            break
    if not frontend_exports and elf_dir.is_dir():
        for cand in elf_dir.rglob("FRONTEND.REL"):
            if cand.is_file():
                try:
                    rel_info = parse_rel_snr1(cand)
                    for _sid, rname, roff in rel_info.exports:
                        frontend_exports[rname] = 0x01E00000 + roff
                except Exception:
                    pass
                break

    hub_names = (
        "HUB_State",
        "HUB_Init",
        "HUB_BuildHud",
        "HUB_UpdateStates",
        "HUB_Update",
        "HUB_Render",
        "HUB_GALLERY_eState",
        "HUB_GalleryHandler",
        "HUB_GalleryRender",
        "HUB_GALLERY_nActiveItem",
        "HUB_GALLERY_uNumCollectedClappers",
        "HUB_GALLERY_Items",
        "HUB_HandleWaiting",
        "HUB_HandleWalking",
        "HUB_HandlePadWhilstWalking",
        "HUB_HandleRequestEnter",
        "HUB_StartEnterPortal",
        "HUB_HandleEnterPortal",
        "HUB_StartExitPortal",
        "HUB_HandleExitPortal",
        "HUB_InitialisePlayerPosition",
        "HUB_StartPlayerOnPath",
        "HUB_MovePlayerOnPath",
        "HUB_SetQuinnTargetNode",
        "HUB_Nodes",
        "HUB_NodeAssociations",
        "HUB_NodeBlocks",
        "HUB_pCurrentNode",
        "HUB_pTargetNode",
        "HUB_nDirection",
        "HUB_pCurrentPath",
        "HUB_bUnlockAll",
        "HUB_NodeDisplayData",
        "HUB_GlyphStrings",
        "HUB_DisplayString",
        "HUB_SetupDisplayDataToShow",
        "HUB_UpdateDisplayData",
        "HUB_RenderDisplayData",
        "HUB_GLYPH_X",
        "HUB_GLYPH_Y",
        "HUB_CountMagicCollectedInGame",
        "HUB_FindNodeAssociationFromNode",
        "HUB_FindNodeAssociationDataForLevel",
        "HUB_uLastStartPointID",
        "HUB_FastUpdatePathCamera",
        "HUB_SetCameraState",
        "HUB_StartWaitState",
    )
    hub_exports: Dict[str, int] = {}
    for cand in (
        elf_dir / "MENUS" / "HUB.REL",
        elf_dir / "OVERLAYS" / "HUB.REL",
        elf_dir / "HUB.REL",
    ):
        if cand.is_file():
            try:
                rel_info = parse_rel_snr1(cand)
                for _sid, rname, roff in rel_info.exports:
                    hub_exports[rname] = 0x01E40000 + roff
            except Exception:
                pass
            break
    if not hub_exports and elf_dir.is_dir():
        for cand in elf_dir.rglob("HUB.REL"):
            if cand.is_file():
                try:
                    rel_info = parse_rel_snr1(cand)
                    for _sid, rname, roff in rel_info.exports:
                        hub_exports[rname] = 0x01E40000 + roff
                except Exception:
                    pass
                break

    eofread_va = detect_eofread_va(info)

    addrs_lines = [
        "/* Auto-generated by cith-recomp/targets/ps2_snr1.py from ELF .sndata (SNR1). */",
        "/* 100% binary-neutral across PS2 PAL and PS2 NTSC builds. */",
        "#pragma once",
        "#include <cstdint>",
        "",
        "namespace cith_ps2_addrs {",
        f'inline constexpr const char *kTargetId = "{target_str}";',
        f'inline constexpr const char *kSerial   = "{serial}";',
        f"inline constexpr bool kPalVideo        = {'false' if is_ntsc else 'true'};",
        f"inline constexpr uint32_t kEntryVa     = 0x{info.entry:08X}u;",
        f"inline constexpr uint32_t kVa_eofread  = 0x{eofread_va:08X}u;",
        # The movie player's unnamed state block, from the first hi/lo address pair of FMV_Shutdown
        # (s0 = &state; +0x30 state, +0x14C frame counter).
        f"inline constexpr uint32_t kVa_FMV_State = 0x{detect_hi_lo_data_va(info, 'FMV_Shutdown'):08X}u;",
    ]
    emitted_addrs = {"eofread"}
    for name in override_names:
        if name not in emitted_addrs:
            emitted_addrs.add(name)
            addrs_lines.append(f"inline constexpr uint32_t kVa_{name} = 0x{sym(name):08X}u;")
    for name in frontend_names:
        if name not in emitted_addrs:
            emitted_addrs.add(name)
            addrs_lines.append(f"inline constexpr uint32_t kVa_{name} = 0x{frontend_exports.get(name, 0):08X}u;")
    for name in hub_names:
        if name not in emitted_addrs:
            emitted_addrs.add(name)
            addrs_lines.append(f"inline constexpr uint32_t kVa_{name} = 0x{hub_exports.get(name, 0):08X}u;")
    addrs_lines.extend(["} // namespace cith_ps2_addrs", ""])
    addrs_h = out_dir / "cith_ps2_addrs.h"
    addrs_h.write_text("\n".join(addrs_lines), encoding="utf-8")

    # Populate shared coop/cith-target.h CithTargetSymbols struct from .sndata names.
    target_lines = [
        "/* Auto-generated by cith-recomp/targets/ps2_snr1.py from ELF .sndata (SNR1). */",
        "#ifndef CITH_TARGET_ADDRS_PS2_H",
        "#define CITH_TARGET_ADDRS_PS2_H",
        '#include "cith-target.h"',
        "",
        f"#define CITH_ACTIVE_TARGET_ID   {target_enum}",
        "#define CITH_ACTIVE_TARGET_ARCH CITH_TARGET_ARCH_MIPS_R5900",
        "",
        "static const CithTargetSymbols g_cith_target_symbols = {",
        f"    .target_id            = {target_enum},",
        "    .arch                 = CITH_TARGET_ARCH_MIPS_R5900,",
        f"    .entry_va             = 0x{info.entry:08X}u,",
        f"    .current_level        = 0x{sym('MAIN_uCurLevel'):08X}u,",
        f"    .current_room         = 0x{sym('LEVEL_nActiveSection'):08X}u,",
        f"    .requested_level      = 0x{sym('LEVELEXIT_uRequestedLevel'):08X}u,",
        f"    .level_exit_state     = 0x{sym('LEVELEXIT_eExitState'):08X}u,",
        f"    .house_portals        = 0x{sym('LVLEXITDOOR_Lists'):08X}u,",
        f"    .story_progress       = 0x{sym('SAVEGAME_AllSlotsMainData'):08X}u,",
        f"    .boss_flags           = 0x{sym('BOSS_Boss'):08X}u,",
        f"    .level_magic_records  = 0x{sym('MAINHUD_uMagicCollected'):08X}u,",
        f"    .string_table_base    = 0x{sym('COMMS_Queue'):08X}u,",
        f"    .cat_actor_base       = 0x{sym('CutSceneCatAD'):08X}u,",
        f"    .cat_position         = 0x{sym('PLAYER_facingForward'):08X}u,",
        f"    .cat_hp               = 0x{sym('BOSS_pHealthContainer'):08X}u,",
        f"    .cat_lives            = 0x{sym('PLAYER_bInfiniteLives'):08X}u,",
        "    .frontend_menu_table  = 0x00000000u,",
        f"    .pause_menu_table     = 0x{sym('PAUSEMENU_Menus'):08X}u,",
        f"    .pause_root_rows      = 0x{sym('PAUSEMENU_MainItems'):08X}u,",
        f"    .save_menu_state      = 0x{sym('SAVEGAME_CurrentState'):08X}u,",
        f"    .load_menu_state      = 0x{sym('SAVEGAME_CurrentState'):08X}u,",
        f"    .dialogue_state       = 0x{sym('COMMS_Hud'):08X}u,",
        f"    .dialogue_speaker     = 0x{sym('FISH_uCatResponseAudioId'):08X}u,",
        "    .fn_hub_update_states = 0x00000000u,",
        f"    .fn_game_frame        = 0x{sym('RENDER_MainRender'):08X}u,",
        f"    .fn_world_step        = 0x{sym('UPDATE_WorldUpdateBeforePlayer'):08X}u,",
        f"    .fn_world_post_step   = 0x{sym('PLAYER_Update'):08X}u,",
        f"    .fn_world_camera_step = 0x{sym('CAMCS_GenerateCamera'):08X}u,",
        f"    .fn_dialogue_update   = 0x{sym('COMMS_Update'):08X}u,",
        f"    .fn_cat_apply_damage  = 0x{sym('PLAYER_KillPlayer'):08X}u,",
        f"    .fn_cat_spend_life    = 0x{sym('PLAYER_KillPlayer_IMMEDIATE'):08X}u,",
        "};",
        "",
        "#define CITH_SYM(field) (g_cith_target_symbols.field)",
        "#endif /* CITH_TARGET_ADDRS_PS2_H */",
        "",
    ]
    target_h = out_dir / "cith_target_addrs_ps2.h"
    target_h.write_text("\n".join(target_lines), encoding="utf-8")
    return addrs_h, target_h


def _detect_rel_code_end(rel: Snr1RelInfo, rel_bytes: bytes) -> int:
    """Detect the exact end of executable MIPS code inside an SNR1 .REL module."""
    max_code_rel = max((po for po, _, rt, _ in rel.relocs if rt in (4, 5, 6)), default=0x100)
    min_data_rel = min((po for po, _, rt, _ in rel.relocs if rt == 2), default=len(rel_bytes))
    exps_sorted = sorted((off, name) for _, name, off in rel.exports if off >= 0x100)
    # Advance past any pure-leaf functions (e.g. __muldi3) that appear right after
    # max_code_rel without needing relocations of their own: a function ends with JR $ra.
    last_code_end = max_code_rel
    for idx, (off, _name) in enumerate(exps_sorted):
        if off >= min_data_rel:
            return off
        if off <= max_code_rel:
            continue
        next_off = exps_sorted[idx + 1][0] if idx + 1 < len(exps_sorted) else min_data_rel
        # Check whether [off, next_off) contains a JR $ra (0x03E00008) instruction.
        has_jr = False
        for probe in range(off & ~3, min(next_off, len(rel_bytes) - 4), 4):
            if struct.unpack_from("<I", rel_bytes, probe)[0] == 0x03E00008:
                has_jr = True
                break
        if has_jr:
            last_code_end = next_off
            continue
        return off
    return (last_code_end + 0x7F) & ~0x7F


def _build_minimal_mips_elf32(
    base_va: int,
    code_start_off: int,
    code_end_off: int,
    image: bytes,
    mem_size: int,
    entry_va: int,
) -> bytes:
    """Pack a relocated SNR1 .REL image into a valid MIPS ELF32 for ps2_recomp."""
    code_bytes = image[code_start_off:code_end_off]
    data_bytes = image[code_end_off:]
    code_va = base_va + code_start_off
    data_va = base_va + code_end_off
    data_memsz = max(len(data_bytes), mem_size - code_end_off)

    ehdr_size = 52
    phdr_size = 32
    shdr_size = 40
    phoff = ehdr_size
    num_phdrs = 2

    code_foff = (phoff + num_phdrs * phdr_size + 0xFF) & ~0xFF
    data_foff = (code_foff + len(code_bytes) + 0xFF) & ~0xFF
    shstrtab = b"\x00.text\x00.data\x00.shstrtab\x00"
    shstr_foff = (data_foff + len(data_bytes) + 15) & ~15
    shoff = (shstr_foff + len(shstrtab) + 15) & ~15

    out = bytearray(shoff + 4 * shdr_size)

    # ELF32 header
    struct.pack_into(
        "<16sHHIIIIIHHHHHH",
        out,
        0,
        b"\x7fELF\x01\x01\x01" + b"\x00" * 9,
        2,              # ET_EXEC
        8,              # EM_MIPS
        1,              # EV_CURRENT
        entry_va,
        phoff,
        shoff,
        0x20924001,     # PS2 EE R5900 flags
        ehdr_size,
        phdr_size,
        num_phdrs,
        shdr_size,
        4,              # null, .text, .data, .shstrtab
        3,              # shstrndx
    )

    # Program headers: PT_LOAD (.text) and PT_LOAD (.data)
    struct.pack_into("<IIIIIIII", out, phoff, 1, code_foff, code_va, code_va, len(code_bytes), len(code_bytes), 5, 0x100)
    struct.pack_into("<IIIIIIII", out, phoff + phdr_size, 1, data_foff, data_va, data_va, len(data_bytes), data_memsz, 6, 0x100)

    out[code_foff:code_foff + len(code_bytes)] = code_bytes
    out[data_foff:data_foff + len(data_bytes)] = data_bytes
    out[shstr_foff:shstr_foff + len(shstrtab)] = shstrtab

    # Section headers: 0=NULL, 1=.text, 2=.data, 3=.shstrtab
    struct.pack_into("<IIIIIIIIII", out, shoff + 1 * shdr_size, 1, 1, 6, code_va, code_foff, len(code_bytes), 0, 0, 16, 0)
    struct.pack_into("<IIIIIIIIII", out, shoff + 2 * shdr_size, 7, 1, 3, data_va, data_foff, len(data_bytes), 0, 0, 16, 0)
    struct.pack_into("<IIIIIIIIII", out, shoff + 3 * shdr_size, 13, 3, 0, 0, shstr_foff, len(shstrtab), 0, 0, 1, 0)
    return bytes(out)


def generate_rel_recomp_inputs(
    elf_path: Path,
    rel_path: Path,
    base_va: int,
    out_dir: Path,
    recomp_out_dir: Path,
    call_list_h: Path,
    overlay_id: str,
) -> Dict[str, object]:
    """Relocate an SNR1 .REL overlay at fixed base_va and emit ELF32 + CSV + TOML for ps2_recomp."""
    elf_info = parse_elf_snr1(elf_path)
    elf_exports = {s.name: s.va for s in elf_info.exports}
    syscalls, stubs = parse_ps2_call_list(call_list_h)
    known_handlers = syscalls | stubs

    rel_raw = rel_path.read_bytes()
    rel = parse_rel_snr1(rel_path)

    # Build symbol table: sym[0] = base_va, exports = base_va + soff, imports = elf_exports[name]
    sym_vas: Dict[int, int] = {0: base_va}
    missing_imports: List[str] = []
    for idx in range(rel.sym_cnt):
        n_off, s_off, _ = struct.unpack_from("<III", rel_raw, rel.sym_off + idx * 12)
        name = _read_cstr(rel_raw, n_off)
        if idx == 0:
            sym_vas[0] = base_va
        elif s_off != 0:
            sym_vas[idx] = (base_va + s_off) & 0xFFFFFFFF
        elif name in elf_exports:
            sym_vas[idx] = elf_exports[name]
        elif name:
            missing_imports.append(name)
            sym_vas[idx] = 0

    if missing_imports:
        raise ValueError(f"{rel_path.name}: {len(missing_imports)} unresolved imports: {missing_imports[:10]}")

    # Apply standard SN Systems MIPS RELA relocations
    relocated = bytearray(rel_raw)
    for patch_off, sym_idx, r_type, addend in rel.relocs:
        target = (sym_vas[sym_idx] + addend) & 0xFFFFFFFF
        word = struct.unpack_from("<I", relocated, patch_off)[0]
        if r_type == 2:  # R_MIPS_32
            word = target
        elif r_type == 4:  # R_MIPS_26
            word = (word & 0xFC000000) | ((target >> 2) & 0x03FFFFFF)
        elif r_type == 5:  # R_MIPS_HI16
            hi = ((target + 0x8000) >> 16) & 0xFFFF
            word = (word & 0xFFFF0000) | hi
        elif r_type == 6:  # R_MIPS_LO16
            word = (word & 0xFFFF0000) | (target & 0xFFFF)
        else:
            raise ValueError(f"{rel_path.name}: unsupported reloc type {r_type:#x} at {patch_off:#x}")
        struct.pack_into("<I", relocated, patch_off, word)

    code_start_off = 0x100
    code_end_off = _detect_rel_code_end(rel, rel_raw)
    code_va_start = base_va + code_start_off
    code_va_end = base_va + code_end_off

    out_dir.mkdir(parents=True, exist_ok=True)
    recomp_out_dir.mkdir(parents=True, exist_ok=True)

    synth_elf_path = out_dir / f"{overlay_id}.elf"
    synth_elf_path.write_bytes(
        _build_minimal_mips_elf32(
            base_va=base_va,
            code_start_off=code_start_off,
            code_end_off=code_end_off,
            image=bytes(relocated),
            mem_size=rel.mem_size,
            entry_va=base_va + rel.init_off,
        )
    )

    # Collect functions inside [code_va_start, code_va_end) from exports + internal JAL targets.
    by_va: Dict[int, str] = {}
    for _, name, s_off in rel.exports:
        va = base_va + s_off
        if code_va_start <= va < code_va_end and (va & 3) == 0:
            prev = by_va.get(va)
            if prev is None or (prev.startswith("_") and not name.startswith("_")):
                by_va[va] = name

    for off in range(code_start_off, code_end_off, 4):
        word = struct.unpack_from("<I", relocated, off)[0]
        if (word >> 26) == 3:
            tgt = ((base_va + off) & 0xF0000000) | ((word & 0x03FFFFFF) << 2)
            if code_va_start <= tgt < code_va_end and tgt not in by_va:
                by_va[tgt] = f"{overlay_id}_sub_{tgt:08X}"

    sorted_vas = sorted(by_va.keys())
    csv_lines = ["Name,Start,End,Size"]
    stub_entries: List[str] = []
    seen_names: Dict[str, int] = {}
    for idx, start in enumerate(sorted_vas):
        end = sorted_vas[idx + 1] if idx + 1 < len(sorted_vas) else code_va_end
        raw_name = by_va[start]
        cname = _sanitize_csv_name(raw_name)
        if cname in seen_names:
            seen_names[cname] += 1
            cname = f"{cname}_{seen_names[cname]}"
        else:
            seen_names[cname] = 1
        csv_lines.append(f"{cname},0x{start:08X},0x{end:08X},0x{end - start:X}")
        handler = _should_stub_symbol(raw_name, known_handlers)
        if handler is not None:
            stub_entries.append(f"{handler}@0x{start:08X}")

    csv_path = out_dir / f"{overlay_id}_functions.csv"
    toml_path = out_dir / f"{overlay_id}_recomp.toml"
    csv_path.write_text("\n".join(csv_lines) + "\n", encoding="utf-8")

    def _esc(p: Path) -> str:
        return str(p.resolve()).replace("\\", "/")

    toml_lines = [
        f"# Auto-generated PS2Recomp overlay config for {rel_path.name} @ 0x{base_va:08X}",
        "",
        "[general]",
        f'input = "{_esc(synth_elf_path)}"',
        f'ghidra_output = "{_esc(csv_path)}"',
        f'output = "{_esc(recomp_out_dir)}/"',
        "single_file_output = false",
        "patch_syscalls = false",
        "patch_cop0 = true",
        "patch_cache = true",
        "lean_pc = true",
        "direct_calls = true",
        f"reg_cache = {'false' if os.environ.get('CITH_PS2_NO_REGCACHE') == '1' else 'true'}",
        "stubs = [",
    ]
    for entry in stub_entries:
        toml_lines.append(f'  "{entry}",')
    toml_lines.extend(["]", "skip = []", ""])
    toml_path.write_text("\n".join(toml_lines), encoding="utf-8")

    return {
        "overlay": overlay_id,
        "base_va": f"0x{base_va:08X}",
        "code_range": f"0x{code_va_start:08X}-0x{code_va_end:08X}",
        "elf": str(synth_elf_path),
        "csv": str(csv_path),
        "toml": str(toml_path),
        "functions": len(sorted_vas),
        "stubs": len(stub_entries),
    }


def rewrite_overlay_registration(recomp_out_dir: Path, overlay_id: str) -> Path:
    """Replace an overlay's register_functions.cpp with a PS2Runtime::registerFunction() helper."""
    reg_cpp = recomp_out_dir / "register_functions.cpp"
    text = reg_cpp.read_text(encoding="utf-8")
    entries = re.findall(
        r"g_ps2RecompiledFunctionTable\[\d+\]\s*=\s*([A-Za-z0-9_]+);\s*//\s*(0x[0-9a-fA-F]+)",
        text,
    )
    out_lines = [
        '#include "ps2_runtime.h"',
        "#include <ps2_recompiled_functions.h>",
        '#include "ps2_stubs.h"',
        "#include <ps2_recompiled_stubs.h>",
        '#include "ps2_syscalls.h"',
        "",
        f"void cith_register_overlay_{overlay_id}(PS2Runtime &runtime) {{",
    ]
    for fn_name, addr_hex in entries:
        out_lines.append(f"    runtime.registerFunction({addr_hex}u, {fn_name});")
    out_lines.append("}")
    out_lines.append("")
    reg_cpp.write_text("\n".join(out_lines), encoding="utf-8")
    return reg_cpp


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="CITH PS2 SNR1 symbol & recomp generator")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_gen = sub.add_parser("generate", help="Generate functions.csv, recomp.toml, and symbols.json")
    p_gen.add_argument("elf", type=Path, help="Path to PS2 ELF (e.g. SLES_520.34)")
    p_gen.add_argument("--out-dir", type=Path, required=True, help="Output dir for CSV/TOML/JSON")
    p_gen.add_argument("--recomp-out", type=Path, required=True, help="Output dir for ps2_recomp C++")
    p_gen.add_argument("--call-list", type=Path, required=True, help="Path to ps2_call_list.h")
    p_gen.add_argument("--single-file", action="store_true", help="Emit single C++ file")

    p_rel = sub.add_parser("inspect-rel", help="Inspect an SNR1 .REL overlay")
    p_rel.add_argument("rel", type=Path, help="Path to .REL file")

    p_r2e = sub.add_parser("generate-rel", help="Relocate .REL at fixed base VA and generate ps2_recomp inputs")
    p_r2e.add_argument("elf", type=Path, help="Path to main PS2 ELF (e.g. SLES_520.34)")
    p_r2e.add_argument("rel", type=Path, help="Path to .REL overlay")
    p_r2e.add_argument("--base-va", type=lambda s: int(s, 0), required=True, help="Fixed EE base VA (e.g. 0x01E00000)")
    p_r2e.add_argument("--overlay-id", required=True, help="Short identifier (e.g. frontend, hub)")
    p_r2e.add_argument("--out-dir", type=Path, required=True)
    p_r2e.add_argument("--recomp-out", type=Path, required=True)
    p_r2e.add_argument("--call-list", type=Path, required=True)

    p_reg = sub.add_parser("rewrite-overlay-reg", help="Rewrite overlay register_functions.cpp to registerFunction()")
    p_reg.add_argument("recomp_dir", type=Path)
    p_reg.add_argument("--overlay-id", required=True)

    args = parser.parse_args(argv)
    if args.cmd == "rewrite-overlay-reg":
        p = rewrite_overlay_registration(args.recomp_dir, args.overlay_id)
        print(f"Rewrote {p}")
        return 0
    if args.cmd == "generate":
        res = generate_recomp_inputs(
            args.elf,
            args.out_dir,
            args.recomp_out,
            args.call_list,
            single_file=args.single_file,
        )
        print(json.dumps(res, indent=2))
        return 0
    if args.cmd == "generate-rel":
        res = generate_rel_recomp_inputs(
            args.elf,
            args.rel,
            args.base_va,
            args.out_dir,
            args.recomp_out,
            args.call_list,
            args.overlay_id,
        )
        print(json.dumps(res, indent=2))
        return 0
    if args.cmd == "inspect-rel":
        r = parse_rel_snr1(args.rel)
        print(
            f"{r.path.name}: mod={r.mod_name!r} file={r.file_size:#x} mem={r.mem_size:#x} "
            f"init=+{r.init_off:#x} fini=+{r.fini_off:#x} "
            f"imports={len(r.imports)} exports={len(r.exports)} relocs={r.reloc_cnt}"
        )
        rtypes: Dict[int, int] = {}
        for _, _, rt, _ in r.relocs:
            rtypes[rt] = rtypes.get(rt, 0) + 1
        print("  reloc types:", {hex(k): v for k, v in sorted(rtypes.items())})
        print("  sample exports:", [(n, hex(o)) for _, n, o in r.exports[:15]])
        return 0
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
