#!/usr/bin/env python3
"""Binary-neutral symbol table builder & automated PAL->NTSC x86 resolver.

Replaces hardcoded PAL hex constants with per-target symbol maps
(`symbols_<target>.json`) and generated C headers (`va_map_<target>.h`,
`cith_va_map.h`, `cith_target_addrs.h`) implementing `coop/cith-target.h`.

Supports:
  1. Direct emission of the canonical `xbox-pal` symbol & VA tables (identity).
  2. Automated relocation-invariant resolution against an `xbox-ntsc` default.xbe
     using:
       - Per-16KB monotonic PAL->NTSC delta estimation (prevents cross-file false matches)
       - 14-instruction normalized anchor matching + O(N) bidirectional frontier growth
       - Mnemonic-only bracket matching inside small register-swap / frame-size gaps
       - Direct relative-call XRef & memory-operand `.rdata`/`.data` XRef consensus
       - Monotonic struct-delta propagation for unreferenced interior struct fields
       - Identical-offset XDK section matching (`D3DX`, `DSOUND`, `XMV`, `XACTENG`, `WMADEC`)
  3. Loading a pre-resolved or PS2 MIPS symbol JSON (`ps2-pal` / `ps2-ntsc`) and
     emitting the identical `cith_target_addrs.h` C interface.
"""

from __future__ import annotations

import argparse
from collections import Counter, defaultdict
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from typing import Dict, List, Optional, Set, Tuple

HERE = Path(__file__).resolve().parent
CITH_RECOMP_DIR = HERE.parent
REPO_ROOT = CITH_RECOMP_DIR.parent

if str(CITH_RECOMP_DIR) not in sys.path:
    sys.path.insert(0, str(CITH_RECOMP_DIR))
if str(REPO_ROOT / "coop") not in sys.path:
    sys.path.insert(0, str(REPO_ROOT / "coop"))
if str(CITH_RECOMP_DIR / "builder") not in sys.path:
    sys.path.insert(0, str(CITH_RECOMP_DIR / "builder"))

import cith_local_build as clb  # type: ignore
import coop_manifest  # type: ignore
import portal_symbols  # type: ignore
from targets.registry import XdvdfsVolume, inspect_xbe


# Non-VA numeric constants in runtime files that happen to fall in the XBE VA range.
NON_VA_CONSTANTS: Set[int] = {
    0x00080000,  # coop/pal-box.c: RETIRE_WITHOUT_DROP bitflag
    0x000C0900,  # coop/pal-object-qa.c: PCM_MAGIC file header
    0x00100000,  # coop/pal-boss*.c: PS2 RDRAM lower bound
}

# Canonical core struct fields in `CithTargetSymbols` (coop/cith-target.h) -> PAL VAs
CORE_PAL_GLOBALS = {
    "current_level": 0x00262F90,
    "current_room": 0x00262F0C,
    "requested_level": 0x00262F20,
    "level_exit_state": 0x002A0070,
    "house_portals": 0x0024E108,
    "story_progress": 0x002CE27C,
    "boss_flags": 0x002CE276,
    "level_magic_records": 0x002CE284,
    "string_table_base": 0x0030DE00,
    "cat_actor_base": 0x002DD700,
    "cat_position": 0x002DD730,
    "cat_hp": 0x002DD89B,
    "cat_lives": 0x002CE278,
    "frontend_menu_table": 0x0026ECE8,
    "pause_menu_table": 0x0029A8AC,
    "pause_root_rows": 0x0029A8A8,
    "save_menu_state": 0x00268C08,
    "load_menu_state": 0x002674A8,
    "dialogue_state": 0x002C4C00,
    "dialogue_speaker": 0x002C4C3C,
}

CORE_PAL_FUNCTIONS = {
    "fn_hub_update_states": 0x00152260,
    "fn_game_frame": 0x000D9F00,
    "fn_world_step": 0x000D9AD0,
    "fn_world_post_step": 0x000D98C0,
    "fn_world_camera_step": 0x000756F0,
    "fn_dialogue_update": 0x00078C90,
    "fn_cat_apply_damage": 0x00043810,
    "fn_cat_spend_life": 0x00043750,
}

CITH_RUNTIME_FILES = (
    "portal_hook.c", "menu_input.c", "menu_prompts.c", "display_menu.c", "language.c",
    "storage_art.c", "title_press_any.c", "widescreen.c", "xact_perf.c",
    "hud_layout.h", "menu_input.h", "display_menu.h", "language.h",
)


def runtime_source_files() -> List[Path]:
    """Return every C/H file compiled into the native Xbox runtime + Co-op layer."""
    files: List[Path] = []
    seen: Set[Path] = set()

    def _add(p: Path) -> None:
        if p.exists() and p not in seen:
            seen.add(p)
            files.append(p)

    for rel in CITH_RUNTIME_FILES:
        _add(CITH_RECOMP_DIR / rel)
    for name in ("pal-coop-hle", *coop_manifest.ADDONS):
        for ext in (".c", ".h"):
            _add(REPO_ROOT / "coop" / f"{name}{ext}")
    for p in sorted((REPO_ROOT / "coop").glob("pal-*.h")):
        _add(p)
    return files


def scan_runtime_vas(pal_secs) -> Tuple[Set[int], Set[int], Set[int]]:
    """Scan runtime C/H files for all referenced PAL code VAs, data VAs, and direct sub_ calls.

    Recognizes both raw hex literals (pre-codemod) and `CITH_VA_XXXXXXXX` /
    `CITH_SUB_XXXXXXXX` tokens (post-codemod) so regeneration is idempotent.
    """
    hex_re = re.compile(r"\b0x0*([0-9a-fA-F]{5,8})[uUlL]*\b")
    va_tok_re = re.compile(r"\bCITH_VA_([0-9A-F]{8})\b")
    sub_re = re.compile(r"\b(?<!__real_)(?<!__wrap_)(?<!CITH_Coop_)sub_([0-9a-fA-F]{8})\b")
    sub_tok_re = re.compile(r"\bCITH_SUB_([0-9A-F]{8})\b")

    code_vas: Set[int] = set()
    data_vas: Set[int] = set()
    sub_vas: Set[int] = set()

    def _classify(val: int) -> Optional[str]:
        for s in pal_secs:
            if s.va <= val < s.va + max(s.vsize, s.raw_size):
                return s.name
        return None

    for p in runtime_source_files():
        txt = p.read_text(encoding="utf-8", errors="replace")
        txt = re.sub(r"/\*.*?\*/", "", txt, flags=re.S)
        txt = re.sub(r"//.*", "", txt)
        for m in hex_re.finditer(txt):
            val = int(m.group(1), 16)
            if val in NON_VA_CONSTANTS:
                continue
            sec = _classify(val)
            if sec in (".text", "D3DX", "DSOUND", "XMV", "XACTENG"):
                code_vas.add(val)
            elif sec in (".rdata", ".data"):
                data_vas.add(val)
        for m in va_tok_re.finditer(txt):
            val = int(m.group(1), 16)
            sec = _classify(val)
            if sec in (".text", "D3DX", "DSOUND", "XMV", "XACTENG"):
                code_vas.add(val)
            elif sec in (".rdata", ".data"):
                data_vas.add(val)
        for m in sub_re.finditer(txt):
            sub_vas.add(int(m.group(1), 16))
        for m in sub_tok_re.finditer(txt):
            sub_vas.add(int(m.group(1), 16))

    # Ensure every manifest address is also included in code_vas / data_vas
    for meta in canonical_pal_manifest().values():
        val = meta["pal_va"]
        if meta["kind"] == "function":
            code_vas.add(val)
        else:
            data_vas.add(val)
    code_vas.update(sub_vas)
    return code_vas, data_vas, sub_vas


def canonical_pal_manifest() -> Dict[str, dict]:
    """Return every named HLE function & global in the PAL build as a single table."""
    table: Dict[str, dict] = {}
    for name, addr, args in clb.XMV:
        full = f"XMVPlayback{name}"
        table[full] = {"kind": "function", "library": "XMV", "pal_va": addr, "stack_bytes": 4 * args}
    for name, addr, args in clb.DSOUND:
        table[name] = {"kind": "function", "library": "DSOUND", "pal_va": addr, "stack_bytes": 4 * args}
    for name, addr, args in clb.MENU:
        table[name] = {"kind": "function", "library": "CITH", "pal_va": addr, "stack_bytes": 4 * args}
    for name, addr in clb.MENU_STATE:
        table[name] = {"kind": "variable", "library": "CITH", "pal_va": addr, "stack_bytes": 0}
    for name, addr in coop_manifest.SESSION_HOOKS.items():
        if name not in table:
            table[name] = {"kind": "function", "library": "CITH", "pal_va": addr, "stack_bytes": 0}
    for name, addr in coop_manifest.DIRECT_SUB_HOOKS.items():
        table[name] = {"kind": "function", "library": "CITH", "pal_va": addr, "stack_bytes": 0}
    for field, addr in CORE_PAL_GLOBALS.items():
        key = f"CORE_{field}"
        table[key] = {"kind": "variable", "library": "CITH", "pal_va": addr, "core_field": field}
    for field, addr in CORE_PAL_FUNCTIONS.items():
        key = f"CORE_{field}"
        table[key] = {"kind": "function", "library": "CITH", "pal_va": addr, "core_field": field}
    return table


def _read_xbe_from_any(path: Path) -> bytes:
    if path.is_dir():
        return (path / "default.xbe").read_bytes()
    if path.name.lower().endswith(".xbe"):
        return path.read_bytes()
    vol = XdvdfsVolume.open(path)
    if vol and "default.xbe" in vol.entries:
        return vol.read_file("default.xbe")
    raise ValueError(f"Could not read default.xbe from {path}")


_INSN_LINE_RE = re.compile(r"^\s*([0-9a-fA-F]+):\s+(.+)$")
_HEX_CONST_RE = re.compile(r"0x[0-9a-fA-F]+")


def _disasm_text(sec_bytes: bytes, base_va: int) -> Tuple[List[Tuple[int, str, List[int]]], Dict[int, int]]:
    """Disassemble an x86 .text section with objdump into normalized tokens + VA refs."""
    objdump = shutil.which("objdump") or shutil.which("llvm-objdump")
    if not objdump:
        raise RuntimeError("objdump / llvm-objdump is required for binary-neutral x86 matching")
    with tempfile.NamedTemporaryFile(suffix=".bin") as tf:
        tf.write(sec_bytes)
        tf.flush()
        out = subprocess.check_output(
            [objdump, "-D", "-M", "intel", "-b", "binary", "-m", "i386",
             f"--adjust-vma=0x{base_va:x}", "--no-show-raw-insn", tf.name],
            text=True, stderr=subprocess.DEVNULL,
        )
    insns: List[Tuple[int, str, List[int]]] = []
    va_to_idx: Dict[int, int] = {}
    for line in out.splitlines():
        m = _INSN_LINE_RE.match(line)
        if not m:
            continue
        va = int(m.group(1), 16)
        body = m.group(2).split("#", 1)[0].strip()
        refs: List[int] = []

        def _norm(hm: re.Match) -> str:
            val = int(hm.group(0), 16)
            if 0x00011000 <= val < 0x00400000:
                refs.append(val)
                return "<VA>"
            return hm.group(0)

        parts = body.split(None, 1)
        mnem = parts[0]
        if mnem.startswith(("j", "call", "loop")) and len(parts) == 2 and parts[1].startswith("0x"):
            norm = f"{mnem} <REL>"
        else:
            norm = _HEX_CONST_RE.sub(_norm, body)
        va_to_idx[va] = len(insns)
        insns.append((va, norm, refs))
    return insns, va_to_idx


def _detect_front_slider_row_offset(insns: List[Tuple[int, str, List[int]]], idx: Dict[int, int], anchor_va: int) -> int:
    """Detect the [ebp - X] row loop counter inside FrontMenuDraw (0x78 in PAL, 0x4C in NTSC)."""
    if anchor_va not in idx:
        return 0x78
    i = idx[anchor_va]
    start = i
    while start > 0 and not (insns[start][1] == "push   ebp" and insns[start + 1][1] == "mov    ebp,esp"):
        start -= 1
    # Look for `sub esp, 0x...` right after prologue: PAL is 0xf8 (row at ebp-0x78), NTSC is 0xcc (row at ebp-0x4c)
    for k in range(start, min(start + 10, len(insns))):
        m = re.match(r"sub\s+esp,0x([0-9a-fA-F]+)", insns[k][1])
        if m:
            frame_sz = int(m.group(1), 16)
            return 0x78 - (0xF8 - frame_sz)
    return 0x78


def resolve_xbox_symbols(pal_source: Path, target_source: Optional[Path] = None,
                         include_all_vas: bool = True) -> dict:
    """Build a complete resolved symbol + VA table for PAL (direct) or NTSC (automated matcher)."""
    pal_xbe = _read_xbe_from_any(pal_source)
    _, _, pal_entry, pal_secs = inspect_xbe(pal_xbe)
    pal_sec_map = {s.name: s for s in pal_secs}
    manifest = canonical_pal_manifest()
    code_vas, data_vas, sub_vas = scan_runtime_vas(pal_secs) if include_all_vas else (set(), set(), set())

    if target_source is None:
        resolved = {
            name: {**meta, "va": meta["pal_va"], "method": "canonical-pal"}
            for name, meta in sorted(manifest.items())
        }
        va_map = {f"0x{va:08X}": va for va in sorted(code_vas | data_vas)}
        sub_map = {f"0x{va:08X}": va for va in sorted(sub_vas)}
        return {
            "target_id": "xbox-pal",
            "arch": "x86-32",
            "entry_va": pal_entry,
            "xbe_sha256": hashlib.sha256(pal_xbe).hexdigest(),
            "front_slider_row_ebp_off": 0x78,
            "matched_count": len(resolved),
            "total_count": len(resolved),
            "va_matched_count": len(va_map),
            "va_total_count": len(va_map),
            "symbols": resolved,
            "va_map": va_map,
            "sub_map": sub_map,
        }

    tgt_xbe = _read_xbe_from_any(target_source)
    _, tgt_region, tgt_entry, tgt_secs = inspect_xbe(tgt_xbe)
    tgt_sec_map = {s.name: s for s in tgt_secs}
    is_pal = (tgt_entry == clb.PAL_ENTRY) or bool(tgt_region & 0x4)
    if is_pal and hashlib.sha256(tgt_xbe).digest() == hashlib.sha256(pal_xbe).digest():
        return resolve_xbox_symbols(pal_source, None, include_all_vas=include_all_vas)

    # 1. Exact regex anchor from portal_symbols.py (works on both PAL and NTSC)
    portal_map = {s["name"]: s["address"] for s in portal_symbols.symbols(tgt_xbe)["symbols"]}

    # 2. Disassemble PAL & Target .text
    p_text = pal_sec_map[".text"]
    t_text = tgt_sec_map[".text"]
    p_raw = pal_xbe[p_text.file_offset : p_text.file_offset + p_text.raw_size]
    t_raw = tgt_xbe[t_text.file_offset : t_text.file_offset + t_text.raw_size]
    p_insns, p_idx = _disasm_text(p_raw, p_text.va)
    t_insns, t_idx = _disasm_text(t_raw, t_text.va)
    p_norms = [x[1] for x in p_insns]
    t_norms = [x[1] for x in t_insns]
    p_mnems = [x.split()[0] for x in p_norms]
    t_mnems = [x.split()[0] for x in t_norms]

    # 3. Estimate smooth per-16KB monotonic VA delta curve from unique 16-insn anchors
    win16: Dict[Tuple[str, ...], List[int]] = defaultdict(list)
    for i in range(len(t_norms) - 16):
        win16[tuple(t_norms[i : i + 16])].append(i)
    bucket_ds: Dict[int, List[int]] = defaultdict(list)
    max_shift = abs(t_text.raw_size - p_text.raw_size) + 8192
    for pi in range(0, len(p_norms) - 16, 4):
        hits = win16.get(tuple(p_norms[pi : pi + 16]))
        if hits and len(hits) == 1:
            d = t_insns[hits[0]][0] - p_insns[pi][0]
            if -max_shift <= d <= max_shift:
                bucket_ds[p_insns[pi][0] >> 14].append(d)
    bucket_med = {b: sorted(ds)[len(ds) // 2] for b, ds in bucket_ds.items() if ds}
    all_b = sorted(bucket_med)

    def _expected_delta(pva: int) -> int:
        if not all_b:
            return 0
        b = pva >> 14
        if b in bucket_med:
            return bucket_med[b]
        return bucket_med[min(all_b, key=lambda x: abs(x - b))]

    # 4. Pass 1: monotonic-filtered 14-insn anchor map (strictly 1-to-1 injective:
    # if two PAL sites match the same NTSC insn, keep the one closest to local delta!)
    win14: Dict[Tuple[str, ...], List[int]] = defaultdict(list)
    for i in range(len(t_norms) - 14):
        win14[tuple(t_norms[i : i + 14])].append(i)
    raw_pairs: List[Tuple[int, int, int]] = []  # (err_bytes, pi, ti)
    for pi in range(len(p_norms) - 14):
        w = tuple(p_norms[pi : pi + 14])
        if "int3" in w:
            continue
        hits = win14.get(w)
        if not hits:
            continue
        ed = _expected_delta(p_insns[pi][0])
        good = [h for h in hits if abs((t_insns[h][0] - p_insns[pi][0]) - ed) <= 3072]
        if len(good) == 1:
            ti = good[0]
            err = abs((t_insns[ti][0] - p_insns[pi][0]) - ed)
            raw_pairs.append((err, pi, ti))
    raw_pairs.sort(key=lambda x: x[0])
    pi_to_ti: Dict[int, int] = {}
    used_ti: Set[int] = set()
    for _, pi, ti in raw_pairs:
        for k in range(14):
            pk, tk = pi + k, ti + k
            if pk not in pi_to_ti and tk not in used_ti:
                pi_to_ti[pk] = tk
                used_ti.add(tk)

    # 5. Pass 2: O(N) bidirectional frontier growth outward from anchors (also 1-to-1 injective)
    # Stop at `int3` padding so growth never slides across function boundaries into identical stubs.
    frontier = list(pi_to_ti.items())
    while frontier:
        nxt = []
        for pi, ti in frontier:
            if p_norms[pi] == "int3":
                continue
            for step in (1, -1):
                np, nt = pi + step, ti + step
                if (0 <= np < len(p_norms) and 0 <= nt < len(t_norms)
                        and np not in pi_to_ti and nt not in used_ti):
                    if p_norms[np] != "int3" and p_norms[np] == t_norms[nt]:
                        pi_to_ti[np] = nt
                        used_ti.add(nt)
                        nxt.append((np, nt))
        frontier = nxt

    # 6. Collect call-target XRef votes & data-global XRef votes strictly from matched insns
    data_votes: Dict[int, Counter] = defaultdict(Counter)
    call_votes: Dict[int, Counter] = defaultdict(Counter)
    for pi, ti in pi_to_ti.items():
        pva, pnorm, prefs = p_insns[pi]
        tva, tnorm, trefs = t_insns[ti]
        if len(prefs) == len(trefs) and prefs:
            for pr, tr in zip(prefs, trefs):
                data_votes[pr][tr] += 1
        if pnorm == "call <REL>" and tnorm == "call <REL>":
            poff = pva - p_text.va
            toff = tva - t_text.va
            if p_raw[poff] == 0xE8 and t_raw[toff] == 0xE8:
                ptgt = pva + 5 + struct.unpack_from("<i", p_raw, poff + 1)[0]
                ttgt = tva + 5 + struct.unpack_from("<i", t_raw, toff + 1)[0]
                call_votes[ptgt][ttgt] += 1

    # Also build short window index for rare fallback lookups
    win_short: Dict[int, Dict[Tuple[str, ...], List[int]]] = {}
    for wlen in (12, 8, 6):
        wm: Dict[Tuple[str, ...], List[int]] = defaultdict(list)
        for i in range(len(t_norms) - wlen):
            wm[tuple(t_norms[i : i + wlen])].append(i)
        win_short[wlen] = wm

    def _section_of(secs, va: int):
        for s in secs:
            if s.va <= va < s.va + max(s.vsize, s.raw_size):
                return s
        return None

    def _code_candidate_ok(pva: int, tva: int) -> bool:
        if abs((tva - pva) - _expected_delta(pva)) > 4096:
            return False
        if pva not in p_idx:
            return False
        if tva not in t_idx:
            # Handle valid function entry where linear-sweep objdump lost sync at a preceding jump table
            poff = pva - p_text.va
            toff = tva - t_text.va
            if 0 <= poff <= len(p_raw) - 3 and 0 <= toff <= len(t_raw) - 3:
                return p_raw[poff : poff + 3] == t_raw[toff : toff + 3]
            return False
        pi, ti = p_idx[pva], t_idx[tva]
        # Verify call-preceded parity and local mnemonic signature
        p_after = pi > 0 and p_norms[pi - 1].startswith("call")
        t_after = ti > 0 and t_norms[ti - 1].startswith("call")
        if p_after != t_after:
            return False
        if p_after:
            for k in range(2, 5):
                if pi >= k and p_norms[pi - k].startswith("push   0x"):
                    if ti < k or t_norms[ti - k] != p_norms[pi - k]:
                        return False
        kmax = min(4, len(p_mnems) - pi, len(t_mnems) - ti)
        return p_mnems[pi : pi + kmax] == t_mnems[ti : ti + kmax]

    def _resolve_code_va(pva: int) -> Tuple[Optional[int], str]:
        psec = _section_of(pal_secs, pva)
        if psec and psec.name != ".text" and psec.name in tgt_sec_map:
            tsec = tgt_sec_map[psec.name]
            off = pva - psec.va
            if off + 4 <= min(psec.raw_size, tsec.raw_size):
                pb = pal_xbe[psec.file_offset + off : psec.file_offset + off + 8]
                tb = tgt_xbe[tsec.file_offset + off : tsec.file_offset + off + 8]
                if pb == tb or (abs(psec.raw_size - tsec.raw_size) <= 0x60 and pb[:2] == tb[:2]):
                    return tsec.va + off, f"xdk-section-{psec.name}"
        # Prefer exact va-xref (function pointer table / callback) for tiny stubs
        if pva in data_votes:
            top_va, top_cnt = data_votes[pva].most_common(1)[0]
            tot = sum(data_votes[pva].values())
            if top_cnt * 2 > tot and _code_candidate_ok(pva, top_va):
                return top_va, f"va-xref({top_cnt}/{tot})"
        if pva in p_idx:
            pi = p_idx[pva]
            if pi in pi_to_ti:
                tva = t_insns[pi_to_ti[pi]][0]
                if _code_candidate_ok(pva, tva):
                    return tva, "insn-map"
        if pva in call_votes:
            top_va, top_cnt = call_votes[pva].most_common(1)[0]
            tot = sum(call_votes[pva].values())
            if top_cnt * 2 > tot and _code_candidate_ok(pva, top_va):
                return top_va, f"call-xref({top_cnt}/{tot})"
        # Pass 3: bracketed matching between nearest monotonic anchors
        if pva in p_idx:
            pi = p_idx[pva]
            p_after = pi > 0 and p_norms[pi - 1].startswith("call")
            bef = next((k for k in range(pi - 1, max(-1, pi - 500), -1) if k in pi_to_ti), None)
            aft = next((k for k in range(pi + 1, min(len(p_insns), pi + 500)) if k in pi_to_ti), None)
            if bef is not None and aft is not None:
                tb, ta = pi_to_ti[bef], pi_to_ti[aft]
                if tb < ta:
                    # Expected proportional index inside [tb, ta]
                    frac = (pi - bef) / max(1, aft - bef)
                    exp_ti = tb + frac * (ta - tb)
                    # Pass 3a: exact normalized instruction window inside bracket
                    for pre, post in ((6, 6), (4, 6), (6, 4), (4, 4), (4, 2), (2, 4), (3, 3)):
                        if pi >= pre and pi + post <= len(p_norms):
                            pat = tuple(p_norms[pi - pre : pi + post])
                            lo_ti = max(pre, tb)
                            hi_ti = min(len(t_norms) - post, ta)
                            cands = [
                                ti for ti in range(lo_ti, hi_ti + 1)
                                if tuple(t_norms[ti - pre : ti + post]) == pat
                                and (ti > 0 and t_norms[ti - 1].startswith("call")) == p_after
                                and (not p_after or all(
                                    ti >= k and t_norms[ti - k] == p_norms[pi - k]
                                    for k in range(2, 5)
                                    if pi >= k and p_norms[pi - k].startswith("push   0x")
                                ))
                            ]
                            if len(cands) == 1:
                                return t_insns[cands[0]][0], f"norm-bracket-{pre}+{post}"
                    # Pass 3b: mnemonic-only window inside bracket (longer contexts first)
                    for pre, post in ((6, 6), (5, 5), (4, 8), (8, 4), (4, 16), (2, 16), (6, 12), (4, 12), (3, 12), (8, 3), (9, 3), (4, 6), (6, 4), (4, 4), (3, 6), (6, 3), (3, 4), (4, 3), (10, 2), (9, 2), (8, 2), (6, 2), (3, 3)):
                        if pi >= pre and pi + post <= len(p_mnems):
                            pat = tuple(p_mnems[pi - pre : pi + post])
                            lo_ti = max(pre, tb)
                            hi_ti = min(len(t_mnems) - post, ta)
                            cands = [
                                ti for ti in range(lo_ti, hi_ti + 1)
                                if tuple(t_mnems[ti - pre : ti + post]) == pat
                                and (ti > 0 and t_norms[ti - 1].startswith("call")) == p_after
                                and all(
                                    ti >= k and t_norms[ti - k] == p_norms[pi - k]
                                    for k in range(2, min(pre, 5) + 1)
                                    if p_norms[pi - k].startswith("push   0x")
                                )
                            ]
                            if len(cands) > 1 and pi >= 4:
                                exact_pre = [
                                    ti for ti in cands
                                    if ti >= 4 and p_norms[pi - 4 : pi + 1] == t_norms[ti - 4 : ti + 1]
                                ]
                                if len(exact_pre) == 1:
                                    return t_insns[exact_pre[0]][0], f"mnem-bracket-exactpre-{pre}+{post}"
                                if exact_pre:
                                    cands = exact_pre
                            if len(cands) == 1:
                                return t_insns[cands[0]][0], f"mnem-bracket-{pre}+{post}"
                            if len(cands) > 1 and pre + post >= 8:
                                best = min(cands, key=lambda ti: abs(ti - exp_ti))
                                second = sorted(abs(ti - exp_ti) for ti in cands)[1]
                                if abs(best - exp_ti) * 2 < second:
                                    return t_insns[best][0], f"mnem-bracket-pos-{pre}+{post}"
            # Monotonic local mnemonic-only window (both sides of instruction)
            ed = _expected_delta(pva)
            exp_va = pva + ed
            for radius in (192, 512, 1024):
                for pre, post in ((6, 12), (4, 14), (8, 3), (6, 8), (4, 10), (4, 6), (4, 4), (4, 3)):
                    if pi >= pre and pi + post <= len(p_mnems):
                        pat = tuple(p_mnems[pi - pre : pi + post])
                        cands = [
                            ti for ti in range(pre, len(t_mnems) - post)
                            if abs(t_insns[ti][0] - exp_va) <= radius
                            and tuple(t_mnems[ti - pre : ti + post]) == pat
                            and (ti > 0 and t_norms[ti - 1].startswith("call")) == p_after
                            and all(
                                ti >= k and t_norms[ti - k] == p_norms[pi - k]
                                for k in range(2, min(pre, 5) + 1)
                                if p_norms[pi - k].startswith("push   0x")
                            )
                        ]
                        if len(cands) > 1 and pi >= 4:
                            exact_pre = [
                                ti for ti in cands
                                if ti >= 4 and p_norms[pi - 4 : pi + 1] == t_norms[ti - 4 : ti + 1]
                            ]
                            if exact_pre:
                                cands = exact_pre
                        if len(cands) == 1:
                            return t_insns[cands[0]][0], f"local-mnem-{pre}+{post}@{radius}"
            # Last resort: monotonic centered short window
            for pre, post in ((6, 6), (4, 8), (8, 4), (3, 5), (0, 8), (8, 0), (0, 6)):
                wlen = pre + post
                if wlen in win_short and pi >= pre and pi + post <= len(p_norms):
                    hits = [h + pre for h in win_short[wlen].get(tuple(p_norms[pi - pre : pi + post]), ())]
                    near = [h for h in hits if abs((t_insns[h][0] - pva) - ed) <= 3072
                            and (h > 0 and t_norms[h - 1].startswith("call")) == p_after
                            and (not p_after or all(
                                h >= k and t_norms[h - k] == p_norms[pi - k]
                                for k in range(2, 5)
                                if pi >= k and p_norms[pi - k].startswith("push   0x")
                            ))]
                    if len(near) == 1:
                        return t_insns[near[0]][0], f"center-{pre}+{post}"
        return None, "unresolved"

    # Build monotonic data-section lookup for direct + struct-delta resolution
    voted_data_sorted = sorted(
        (pr, c.most_common(1)[0][0])
        for pr, c in data_votes.items()
        if pr >= p_text.va + p_text.vsize and c.most_common(1)[0][1] * 2 > sum(c.values())
    )

    def _resolve_data_va(pva: int) -> Tuple[Optional[int], str]:
        votes = data_votes.get(pva)
        if votes:
            top_va, top_cnt = votes.most_common(1)[0]
            total_v = sum(votes.values())
            if top_cnt * 2 > total_v:
                return top_va, f"xref-consensus({top_cnt}/{total_v})"
        # Struct-offset fallback from nearest resolved global within 0x400 bytes in same section
        psec = _section_of(pal_secs, pva)
        best = None
        for b_pva, b_tva in voted_data_sorted:
            dist = abs(pva - b_pva)
            if dist <= 0x400 and _section_of(pal_secs, b_pva) == psec:
                if best is None or dist < best[0]:
                    best = (dist, b_pva, b_tva)
        if best is not None:
            _, b_pva, b_tva = best
            return b_tva + (pva - b_pva), f"struct-delta(0x{b_pva:X})"
        return None, "unresolved"

    def _resolve_callback_store_va(pva: int) -> Tuple[Optional[int], str]:
        """Callbacks stored with `mov dword [global], imm32`, for entries the linear sweep skipped.

        A jump table right before a function can desync objdump, so the entry is in no instruction
        index. Find the PAL stores of the entry, map each stored-to global, and take the target
        entry that the same global receives near the expected delta with the same prologue bytes.
        """
        poff = pva - p_text.va
        if not 0 <= poff <= len(p_raw) - 8:
            return None, "unresolved"
        prologue = p_raw[poff : poff + 6]
        exp = pva + _expected_delta(pva)
        imm = struct.pack("<I", pva)
        votes: Counter = Counter()
        start = 0
        while True:
            at = p_raw.find(imm, start)
            if at < 0:
                break
            start = at + 1
            if at < 6 or p_raw[at - 6 : at - 4] != b"\xC7\x05":
                continue
            slot_va = struct.unpack_from("<I", p_raw, at - 4)[0]
            t_slot, _ = _resolve_data_va(slot_va)
            if t_slot is None:
                continue
            needle = b"\xC7\x05" + struct.pack("<I", t_slot)
            tat = t_raw.find(needle)
            while tat >= 0:
                tva = struct.unpack_from("<I", t_raw, tat + 6)[0]
                toff = tva - t_text.va
                if abs(tva - exp) <= 4096 and 0 <= toff <= len(t_raw) - 6 and t_raw[toff : toff + 6] == prologue:
                    votes[tva] += 1
                tat = t_raw.find(needle, tat + 1)
        if len(votes) == 1:
            tva, cnt = votes.most_common(1)[0]
            return tva, f"store-xref({cnt})"
        return None, "unresolved"

    # Resolve all named manifest symbols
    resolved: Dict[str, dict] = {}
    matched = 0
    for name, meta in sorted(manifest.items()):
        pva = meta["pal_va"]
        va: Optional[int] = None
        method = "unresolved"

        if name in portal_map:
            va, method = portal_map[name], "portal-signature"
        elif meta.get("core_field") == "fn_hub_update_states" and "HUB_UpdateStates" in portal_map:
            va, method = portal_map["HUB_UpdateStates"], "portal-signature"
        elif meta.get("core_field") == "level_exit_state" and "LEVELEXIT_eExitState" in portal_map:
            va, method = portal_map["LEVELEXIT_eExitState"], "portal-signature"
        elif meta.get("core_field") == "requested_level" and "LEVELEXIT_uRequestedLevel" in portal_map:
            va, method = portal_map["LEVELEXIT_uRequestedLevel"], "portal-signature"
        elif meta["kind"] == "function":
            va, method = _resolve_code_va(pva)
            if va is None:
                va, method = _resolve_callback_store_va(pva)
        else:
            va, method = _resolve_data_va(pva)

        if va is not None:
            matched += 1
        resolved[name] = {**meta, "va": va, "method": method}

    # Resolve every runtime code VA, data VA, and direct sub_ call
    named_va_by_pal: Dict[int, Tuple[int, str]] = {
        meta["pal_va"]: (meta["va"], meta["method"])
        for meta in resolved.values()
        if meta.get("va") is not None
    }
    va_map: Dict[str, Optional[int]] = {}
    va_methods: Dict[str, str] = {}
    va_matched = 0
    for pva in sorted(code_vas):
        if pva in named_va_by_pal:
            tva, meth = named_va_by_pal[pva]
        else:
            tva, meth = _resolve_code_va(pva)
        va_map[f"0x{pva:08X}"] = tva
        va_methods[f"0x{pva:08X}"] = meth
        if tva is not None:
            va_matched += 1
    for pva in sorted(data_vas):
        key = f"0x{pva:08X}"
        if key in va_map:
            continue
        if pva in named_va_by_pal:
            tva, meth = named_va_by_pal[pva]
        else:
            tva, meth = _resolve_data_va(pva)
        va_map[key] = tva
        va_methods[key] = meth
        if tva is not None:
            va_matched += 1

    sub_map: Dict[str, Optional[int]] = {
        f"0x{sva:08X}": va_map.get(f"0x{sva:08X}")
        for sva in sorted(sub_vas)
    }

    front_slider_anchor = va_map.get("0x0014AC1D")
    front_slider_ebp_off = (
        _detect_front_slider_row_offset(t_insns, t_idx, front_slider_anchor)
        if front_slider_anchor else 0x78
    )

    return {
        "target_id": "xbox-pal" if is_pal else "xbox-ntsc",
        "arch": "x86-32",
        "entry_va": tgt_entry,
        "xbe_sha256": hashlib.sha256(tgt_xbe).hexdigest(),
        "front_slider_row_ebp_off": front_slider_ebp_off,
        "matched_count": matched,
        "total_count": len(resolved),
        "va_matched_count": va_matched,
        "va_total_count": len(va_map),
        "symbols": resolved,
        "va_map": va_map,
        "sub_map": sub_map,
    }


def render_va_map_header(symbol_doc: dict) -> str:
    """Emit `va_map_<target>.h` with `CITH_VA_XXXXXXXX` and `CITH_SUB_XXXXXXXX` macros."""
    tid = symbol_doc["target_id"]
    guard = "CITH_VA_MAP_" + re.sub(r"[^A-Za-z0-9]", "_", tid).upper() + "_H"
    front_off = int(symbol_doc.get("front_slider_row_ebp_off", 0x78))
    lines = [
        f"/* Auto-generated by cith-recomp/targets/symbol_resolver.py for {tid} — DO NOT EDIT. */",
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        f"#define CITH_VA_MAP_TARGET_ID \"{tid}\"",
        f"#define CITH_ACTIVE_ENTRY_VA 0x{symbol_doc['entry_va']:08X}u",
        f"#define CITH_FRONT_SLIDER_ROW_EBP_OFF 0x{front_off:X}u",
        "",
        "/* Canonical PAL VA -> target VA */",
    ]
    for pal_hex, tgt_va in sorted(symbol_doc.get("va_map", {}).items()):
        if tgt_va is None:
            continue
        pal_u32 = int(pal_hex, 16)
        lines.append(f"#define CITH_VA_{pal_u32:08X} 0x{tgt_va:08X}u")

    lines.extend(["", "/* Canonical PAL lifted sub_XXXXXXXX -> target lifted sub_YYYYYYYY */"])
    for pal_hex, tgt_va in sorted(symbol_doc.get("sub_map", {}).items()):
        if tgt_va is None:
            continue
        pal_u32 = int(pal_hex, 16)
        lines.append(f"#define CITH_SUB_{pal_u32:08X} sub_{tgt_va:08X}")

    lines.extend(["", f"#endif /* {guard} */", ""])
    return "\n".join(lines)


def render_va_map_dispatcher() -> str:
    """Emit `targets/cith_va_map.h` selecting PAL or NTSC map at compile time."""
    return """/* Target-neutral VA & lifted-subroutine map dispatcher.
 *
 * Default target is Xbox PAL (`va_map_xbox_pal.h`, identity macros with zero
 * runtime overhead). Define `CITH_TARGET_XBOX_NTSC` to compile the exact same
 * runtime + Co-op sources against Xbox NTSC (`va_map_xbox_ntsc.h`).
 */
#ifndef CITH_VA_MAP_H
#define CITH_VA_MAP_H

#ifdef CITH_TARGET_XBOX_NTSC
#include "va_map_xbox_ntsc.h"
#define CITH_IS_XBOX_NTSC 1
#else
#include "va_map_xbox_pal.h"
#define CITH_IS_XBOX_NTSC 0
#endif

#endif /* CITH_VA_MAP_H */
"""


def render_c_header(symbol_doc: dict) -> str:
    """Emit `cith_target_addrs.h` populating `CithTargetSymbols` + `CITH_ADDR_*` macros."""
    tid = symbol_doc["target_id"]
    c_enum = {
        "xbox-pal": "CITH_TARGET_XBOX_PAL",
        "xbox-ntsc": "CITH_TARGET_XBOX_NTSC",
        "ps2-pal": "CITH_TARGET_PS2_PAL",
        "ps2-ntsc": "CITH_TARGET_PS2_NTSC",
    }.get(tid, "CITH_TARGET_XBOX_PAL")
    c_arch = "CITH_TARGET_ARCH_MIPS_R5900" if symbol_doc.get("arch") == "mips-r5900" else "CITH_TARGET_ARCH_X86_32"

    lines = [
        "/* Auto-generated by cith-recomp/targets/symbol_resolver.py — DO NOT EDIT. */",
        "#ifndef CITH_TARGET_ADDRS_H",
        "#define CITH_TARGET_ADDRS_H",
        "",
        '#include "cith-target.h"',
        "",
        f"#define CITH_ACTIVE_TARGET_ID   {c_enum}",
        f"#define CITH_ACTIVE_TARGET_ARCH {c_arch}",
        f"#define CITH_ACTIVE_ENTRY_VA    0x{symbol_doc['entry_va']:08X}u",
        "",
    ]
    core_inits: Dict[str, int] = {}
    for name, row in sorted(symbol_doc["symbols"].items()):
        va = row.get("va")
        if va is None:
            continue
        macro = re.sub(r"[^A-Za-z0-9_]", "_", name).upper()
        lines.append(f"#define CITH_ADDR_{macro} 0x{va:08X}u")
        if "core_field" in row:
            core_inits[row["core_field"]] = va

    lines.extend([
        "",
        "static const CithTargetSymbols g_cith_target_symbols = {",
        f"    .target_id = {c_enum},",
        f"    .arch = {c_arch},",
        f"    .entry_va = 0x{symbol_doc['entry_va']:08X}u,",
    ])
    for field, va in sorted(core_inits.items()):
        lines.append(f"    .{field} = 0x{va:08X}u,")
    lines.extend([
        "};",
        "",
        "#define CITH_SYM(field) (g_cith_target_symbols.field)",
        "",
        "#endif /* CITH_TARGET_ADDRS_H */",
        "",
    ])
    return "\n".join(lines)


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pal", type=Path, required=True, help="PAL ISO/XISO/XBE reference")
    parser.add_argument("--target", type=Path, help="Optional NTSC ISO/XISO/XBE to resolve against PAL")
    parser.add_argument("--json-out", type=Path, help="Write resolved symbol + VA JSON")
    parser.add_argument("--header-out", type=Path, help="Write generated cith_target_addrs.h")
    parser.add_argument("--va-map-out", type=Path, help="Write generated va_map_<target>.h")
    parser.add_argument("--strict", action="store_true", help="Exit non-zero if any symbol or VA is unresolved")
    args = parser.parse_args(argv)

    doc = resolve_xbox_symbols(args.pal, args.target)
    print(f"Target: {doc['target_id']} (entry 0x{doc['entry_va']:08X}, front_row_off=0x{doc['front_slider_row_ebp_off']:X}) — "
          f"named {doc['matched_count']}/{doc['total_count']}, "
          f"all VAs {doc['va_matched_count']}/{doc['va_total_count']}")
    unresolved_sym = [k for k, v in doc["symbols"].items() if v["va"] is None]
    unresolved_va = [k for k, v in doc.get("va_map", {}).items() if v is None]
    if unresolved_sym:
        print(f"Unresolved named ({len(unresolved_sym)}): {', '.join(unresolved_sym)}")
    if unresolved_va:
        print(f"Unresolved VAs ({len(unresolved_va)}): {', '.join(unresolved_va)}")
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(doc, indent=2) + "\n", encoding="utf-8")
    if args.header_out:
        args.header_out.parent.mkdir(parents=True, exist_ok=True)
        args.header_out.write_text(render_c_header(doc), encoding="utf-8")
    if args.va_map_out:
        args.va_map_out.parent.mkdir(parents=True, exist_ok=True)
        args.va_map_out.write_text(render_va_map_header(doc), encoding="utf-8")
    if args.strict:
        vm = {int(k, 16): v for k, v in doc.get("va_map", {}).items() if v is not None}
        items = sorted(vm.items())
        invs = [(p1, t1, p2, t2) for (p1, t1), (p2, t2) in zip(items, items[1:]) if t1 >= t2]
        if invs:
            print(f"Ordering/duplicate violations ({len(invs)}): "
                  + ", ".join(f"0x{p1:08X}->0x{t1:08X} >= 0x{p2:08X}->0x{t2:08X}" for p1, t1, p2, t2 in invs))
        if unresolved_sym or unresolved_va or invs:
            return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
