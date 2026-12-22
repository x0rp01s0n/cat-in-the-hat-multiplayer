#!/usr/bin/env python3
"""Binary-neutral PS2 VU0 & VU1 microprogram static recompiler (VU -> native AVX2/SSE C++).

Discovers all embedded VU0 and VU1 microprogram DMA/VIF MPG packets from the PS2
ELF's .sndata (SNR1) export symbols (`VU0_*ENTRY_Start..End` and
`VU1_*ENTRY_Start..End`) on both PAL (SLES_*) and NTSC (SLUS_*) builds, and lifts
every instruction pair directly into native C++ with SSE4.1/FMA vector intrinsics
and cycle-accurate hardware pipeline latencies (Q 7/13-cycle FDIV, P EFU, MAC
4-cycle flag queue, CLIP 4-cycle flag queue, VI 1-cycle branch delay, and VF/VI/ACC
RAW stall accounting).

At runtime:
- `executeVU0Microprogram` dispatches directly into `vu0_aot_*`, operating
  in-place on `R5900Context` (`ctx->vu0_vf`, `ctx->vu0_acc`, `ctx->vi`) with zero
  context-copy overhead.
- `VU1Interpreter` dispatches directly into `vu1_aot_*` keyed by VU1 code
  generation + FNV-1a hash, falling back transparently to the interpreter for
  any unrecognized code or when `CITH_PS2_ACCURATE_VU1=1` is set.
"""

from __future__ import annotations

from collections import deque
import struct
import sys
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Set, Tuple

from . import ps2_snr1

VU0_PROGRAM_SPECS: Tuple[Tuple[str, str, str], ...] = (
    ("common", "VU0_COMMONENTRY_Start", "VU0_COMMONENTRY_End"),
)

VU1_PROGRAM_SPECS: Tuple[Tuple[str, str, str], ...] = (
    ("ex",         "VU1_EXENTRY_Start",         "VU1_EXENTRY_End"),
    ("object",     "VU1_OBJECTENTRY_Start",     "VU1_OBJECTENTRY_End"),
    ("level",      "VU1_LEVELENTRY_Start",      "VU1_LEVELENTRY_End"),
    ("levelref",   "VU1_LEVELREFENTRY_Start",   "VU1_LEVELREFENTRY_End"),
    ("levelgloss", "VU1_LEVELGLOSSENTRY_Start", "VU1_LEVELGLOSSENTRY_End"),
)

EFU_LATENCIES: Dict[int, int] = {
    0x70: 11,  # ESADD
    0x71: 18,  # ERSADD
    0x72: 18,  # ELENG
    0x73: 24,  # ERLENG
    0x74: 54,  # EATANxy
    0x75: 54,  # EATANxz
    0x76: 12,  # ESUM
    0x78: 12,  # ESQRT
    0x79: 18,  # ERSQRT
    0x7A: 12,  # ERCPR
    0x7C: 29,  # ESIN
    0x7D: 54,  # EATAN
    0x7E: 44,  # EEXP
}


def fnv1a64(data: bytes) -> int:
    h = 0xCBF29CE484222325
    for b in data:
        h ^= b
        h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def _sign_extend(val: int, bits: int) -> int:
    sign = 1 << (bits - 1)
    return (val ^ sign) - sign


def _dest_comp_first(dest: int) -> int:
    if dest & 8:
        return 0
    if dest & 4:
        return 1
    if dest & 2:
        return 2
    return 3


def _lane_bit(comp: int) -> int:
    return 1 << (3 - (comp & 3))


def _extract_vu1_image(raw: bytes) -> Tuple[bytes, int]:
    """Replay VIF_MPG commands in a DMA packet buffer into a flat VU code image."""
    mem = bytearray(16384)
    max_end = 0
    pos = 0
    while pos + 4 <= len(raw):
        w = struct.unpack_from("<I", raw, pos)[0]
        cmd = (w >> 24) & 0x7F
        if cmd == 0x4A:  # VIF_MPG
            num = (w >> 16) & 0xFF
            if num == 0:
                num = 256
            addr = (w & 0xFFFF) * 8
            byte_len = num * 8
            src_start = pos + 4
            src_end = src_start + byte_len
            if src_end <= len(raw) and addr + byte_len <= len(mem):
                mem[addr:addr + byte_len] = raw[src_start:src_end]
                if addr + byte_len > max_end:
                    max_end = addr + byte_len
            pos = src_end
        else:
            pos += 4
    return bytes(mem[:max_end]), max_end


def _is_nop_pair(lo: int, hi: int) -> bool:
    if lo == 0 and hi == 0:
        return True
    if hi & 0x80000000:
        return False
    op = hi & 0x3F
    upper_nop = (hi == 0)
    if op >= 0x3C:
        sp = (hi & 3) | ((hi >> 4) & 0x7C)
        upper_nop = sp in (0x2F, 0x30)
    return upper_nop and (lo in (0, 0x8000033C))


def _is_xtop_or_xitop(lo: int, hi: int) -> bool:
    if hi & 0x80000000:
        return False
    if ((lo >> 25) & 0x7F) == 0x40 and (lo & 0x3F) >= 0x3C:
        sp = (lo & 3) | ((lo >> 4) & 0x7C)
        return sp in (0x68, 0x69)
    return False


def _upper_vf_write_reg(hi: int) -> int:
    op = hi & 0x3F
    if op >= 0x3C:
        sp = (hi & 3) | ((hi >> 4) & 0x7C)
        if sp in (0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x1D):
            return (hi >> 16) & 0x1F  # ft
        return 0  # ACC/CLIP/NOP
    return (hi >> 6) & 0x1F  # fd


def _upper_reads_q(hi: int) -> bool:
    op = hi & 0x3F
    if op >= 0x3C:
        sp = (hi & 3) | ((hi >> 4) & 0x7C)
        return sp in (0x1C, 0x20, 0x21, 0x24, 0x25)
    return op in (0x1C, 0x20, 0x21, 0x24, 0x25)


def _lower_reads_vf(lo: int, hi: int) -> Set[int]:
    if hi & 0x80000000 or lo in (0, 0x8000033C):
        return set()
    op_hi = (lo >> 25) & 0x7F
    fs = (lo >> 11) & 0x1F
    ft = (lo >> 16) & 0x1F
    if op_hi == 0x01:  # SQ
        return {fs}
    if op_hi == 0x40:
        op_lo = lo & 0x3F
        if op_lo >= 0x3C:
            sp = (lo & 3) | ((lo >> 4) & 0x7C)
            if sp in (0x30, 0x31, 0x35, 0x37, 0x3C, 0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x78, 0x79, 0x7A, 0x7C, 0x7D, 0x7E):
                return {fs}
            if sp in (0x38, 0x3A):  # DIV, RSQRT
                return {fs, ft}
            if sp == 0x39:  # SQRT
                return {ft}
    return set()


def _lower_writes_vf(lo: int, hi: int) -> int:
    if hi & 0x80000000 or lo in (0, 0x8000033C):
        return 0
    op_hi = (lo >> 25) & 0x7F
    ft = (lo >> 16) & 0x1F
    if op_hi == 0x00:  # LQ
        return ft
    if op_hi == 0x40:
        op_lo = lo & 0x3F
        if op_lo >= 0x3C:
            sp = (lo & 3) | ((lo >> 4) & 0x7C)
            if sp in (0x30, 0x31, 0x34, 0x36, 0x3D, 0x40, 0x41, 0x64):
                return ft
    return 0


def _decode_pair_usage(lo: int, hi: int) -> Dict[str, object]:
    """Decode per-lane VF/VI/ACC/Q/P/MAC/CLIP pipeline usage of one VU instruction pair."""
    vf_r: List[Tuple[int, int]] = []
    vf_w: List[Tuple[int, int, int]] = []
    vi_r = 0
    vi_w: List[Tuple[int, int]] = []
    acc_r = 0
    acc_w = 0
    reads_q = _upper_reads_q(hi)
    wait_q = False
    fdiv_lat = 0
    reads_p = False
    wait_p = False
    efu_lat = 0
    writes_clip = False
    reads_clip = False
    writes_fcset = False
    reads_mac = False
    delays_branch_vi = 0

    op = hi & 0x3F
    dest_u = (hi >> 21) & 0xF
    ft_u = (hi >> 16) & 0x1F
    fs_u = (hi >> 11) & 0x1F
    fd_u = (hi >> 6) & 0x1F

    if op < 0x3C:
        if op in (0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                  0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
                  0x18, 0x19, 0x1A, 0x1B):
            vf_r += [(fs_u, dest_u), (ft_u, _lane_bit(op & 3))]
            vf_w.append((fd_u, dest_u, 4))
        elif op in (0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F):
            vf_r += [(fs_u, dest_u), (ft_u, _lane_bit(op & 3))]
            acc_r = dest_u
            vf_w.append((fd_u, dest_u, 4))
        elif op in (0x1C, 0x1D, 0x1E, 0x1F, 0x20, 0x22, 0x24, 0x26):
            vf_r.append((fs_u, dest_u))
            vf_w.append((fd_u, dest_u, 4))
        elif op in (0x21, 0x23, 0x25, 0x27):
            vf_r.append((fs_u, dest_u))
            acc_r = dest_u
            vf_w.append((fd_u, dest_u, 4))
        elif op in (0x28, 0x2A, 0x2B, 0x2C, 0x2F):
            vf_r += [(fs_u, dest_u), (ft_u, dest_u)]
            vf_w.append((fd_u, dest_u, 4))
        elif op in (0x29, 0x2D):
            vf_r += [(fs_u, dest_u), (ft_u, dest_u)]
            acc_r = dest_u
            vf_w.append((fd_u, dest_u, 4))
        elif op == 0x2E:
            vf_r += [(fs_u, 0xE), (ft_u, 0xE)]
            acc_r = 0xE
            vf_w.append((fd_u, 0xE, 4))
    else:
        sp = (hi & 3) | ((hi >> 4) & 0x7C)
        if sp in (0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                  0x18, 0x19, 0x1A, 0x1B):
            vf_r += [(fs_u, dest_u), (ft_u, _lane_bit(sp & 3))]
            acc_w = dest_u
        elif sp in (0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F):
            vf_r += [(fs_u, dest_u), (ft_u, _lane_bit(sp & 3))]
            acc_r = dest_u
            acc_w = dest_u
        elif (0x10 <= sp <= 0x17) or sp == 0x1D:
            vf_r.append((fs_u, dest_u))
            vf_w.append((ft_u, dest_u, 4))
        elif sp in (0x1C, 0x1E, 0x20, 0x22, 0x24, 0x26):
            vf_r.append((fs_u, dest_u))
            acc_w = dest_u
        elif sp in (0x21, 0x23, 0x25, 0x27):
            vf_r.append((fs_u, dest_u))
            acc_r = dest_u
            acc_w = dest_u
        elif sp in (0x28, 0x2A, 0x2C):
            vf_r += [(fs_u, dest_u), (ft_u, dest_u)]
            acc_w = dest_u
        elif sp in (0x29, 0x2D):
            vf_r += [(fs_u, dest_u), (ft_u, dest_u)]
            acc_r = dest_u
            acc_w = dest_u
        elif sp == 0x2E:
            vf_r += [(fs_u, 0xE), (ft_u, 0xE)]
            acc_w = 0xE
        elif sp == 0x1F:
            vf_r += [(fs_u, 0xE), (ft_u, 0x1)]
            writes_clip = True

    u_wreg = vf_w[0][0] if (vf_w and vf_w[0][0] != 0) else 0

    if not (hi & 0x80000000) and lo not in (0, 0x8000033C):
        op_hi = (lo >> 25) & 0x7F
        dest_l = (lo >> 21) & 0xF
        ft_l = (lo >> 16) & 0x1F
        fs_l = (lo >> 11) & 0x1F
        vis, vit, vid = fs_l & 0xF, ft_l & 0xF, (lo >> 6) & 0xF
        if op_hi == 0x00:  # LQ
            vi_r |= (1 << vis)
            if ft_l != u_wreg:
                vf_w.append((ft_l, dest_l, 4))
        elif op_hi == 0x01:  # SQ
            vi_r |= (1 << vit)
            vf_r.append((fs_l, dest_l))
        elif op_hi == 0x04:  # ILW
            vi_r |= (1 << vis)
            vi_w.append((vit, 4))
        elif op_hi == 0x05:  # ISW
            vi_r |= (1 << vis) | (1 << vit)
        elif op_hi in (0x08, 0x09):  # IADDIU, ISUBIU
            vi_r |= (1 << vis)
            vi_w.append((vit, 1))
            delays_branch_vi = vit
        elif op_hi in (0x10, 0x12, 0x13):  # FCEQ, FCAND, FCOR
            reads_clip = True
            vi_w.append((1, 1))
        elif op_hi == 0x11:  # FCSET
            writes_fcset = True
        elif op_hi in (0x14, 0x16, 0x17):
            vi_w.append((vit, 1))
        elif op_hi == 0x18:
            vi_r |= (1 << vis)
            vi_w.append((vit, 1))
        elif op_hi in (0x1A, 0x1B):  # FMAND, FMOR
            reads_mac = True
            vi_r |= (1 << vis)
            vi_w.append((vit, 1))
        elif op_hi == 0x1C:  # FCGET
            reads_clip = True
            vi_w.append((vit, 1))
        elif op_hi == 0x21:  # BAL
            vi_w.append((vit, 1))
        elif op_hi == 0x24:  # JR
            vi_r |= (1 << vis)
        elif op_hi == 0x25:  # JALR
            vi_r |= (1 << vis)
            vi_w.append((vit, 1))
        elif op_hi in (0x28, 0x29):  # IBEQ, IBNE
            vi_r |= (1 << vis) | (1 << vit)
        elif op_hi in (0x2C, 0x2D, 0x2E, 0x2F):
            vi_r |= (1 << vis)
        elif op_hi == 0x40:
            op_lo = lo & 0x3F
            if op_lo in (0x30, 0x31, 0x34, 0x35):
                vi_r |= (1 << vis) | (1 << vit)
                vi_w.append((vid, 1))
                delays_branch_vi = vid
            elif op_lo == 0x32:
                vi_r |= (1 << vis)
                vi_w.append((vit, 1))
                delays_branch_vi = vit
            elif op_lo >= 0x3C:
                sp = (lo & 3) | ((lo >> 4) & 0x7C)
                if sp in (0x30, 0x31):  # MOVE, MR32
                    vf_r.append((fs_l, 0xF if sp == 0x31 else dest_l))
                    if ft_l != u_wreg:
                        vf_w.append((ft_l, dest_l, 4))
                elif sp in (0x34, 0x36):  # LQI, LQD
                    vi_r |= (1 << vis)
                    vi_w.append((vis, 1))
                    delays_branch_vi = vis
                    if ft_l != u_wreg:
                        vf_w.append((ft_l, dest_l, 4))
                elif sp in (0x35, 0x37):  # SQI, SQD
                    vi_r |= (1 << vit)
                    vi_w.append((vit, 1))
                    delays_branch_vi = vit
                    vf_r.append((fs_l, dest_l))
                elif sp == 0x38:  # DIV
                    vf_r += [(fs_l, _lane_bit((lo >> 21) & 3)), (ft_l, _lane_bit((lo >> 23) & 3))]
                    fdiv_lat = 7
                elif sp == 0x39:  # SQRT
                    vf_r.append((ft_l, _lane_bit((lo >> 23) & 3)))
                    fdiv_lat = 7
                elif sp == 0x3A:  # RSQRT
                    vf_r += [(fs_l, _lane_bit((lo >> 21) & 3)), (ft_l, _lane_bit((lo >> 23) & 3))]
                    fdiv_lat = 13
                elif sp == 0x3B:  # WAITQ
                    wait_q = True
                elif sp == 0x3C:  # MTIR
                    vf_r.append((fs_l, _lane_bit((lo >> 21) & 3)))
                    vi_w.append((vit, 1))
                    delays_branch_vi = vit
                elif sp == 0x3D:  # MFIR
                    vi_r |= (1 << vis)
                    if ft_l != u_wreg:
                        vf_w.append((ft_l, dest_l, 4))
                elif sp == 0x64:  # MFP
                    reads_p = True
                    if ft_l != u_wreg:
                        vf_w.append((ft_l, dest_l, 4))
                elif sp in (0x68, 0x69):  # XTOP, XITOP
                    vi_w.append((vit, 1))
                elif sp == 0x6C:  # XGKICK
                    vi_r |= (1 << vis)
                elif sp == 0x7B:  # WAITP
                    wait_p = True
                elif sp in EFU_LATENCIES:
                    efu_lat = EFU_LATENCIES[sp]
                    if 0x70 <= sp <= 0x73:
                        vf_r.append((fs_l, 0xE))
                    elif sp == 0x74:
                        vf_r.append((fs_l, 0xC))
                    elif sp == 0x75:
                        vf_r.append((fs_l, 0xA))
                    elif sp == 0x76:
                        vf_r.append((fs_l, 0xF))
                    else:
                        vf_r.append((fs_l, _lane_bit((lo >> 21) & 3)))

    return {
        "vf_r": [(r, m) for r, m in vf_r if r != 0 and m != 0],
        "vf_w": [(r, m, lat) for r, m, lat in vf_w if r != 0 and m != 0],
        "vi_r": vi_r & ~1,
        "vi_w": [(r, lat) for r, lat in vi_w if r != 0],
        "acc_r": acc_r,
        "acc_w": acc_w,
        "reads_q": reads_q,
        "wait_q": wait_q,
        "fdiv_lat": fdiv_lat,
        "reads_p": reads_p,
        "wait_p": wait_p,
        "efu_lat": efu_lat,
        "writes_clip": writes_clip,
        "reads_clip": reads_clip,
        "writes_fcset": writes_fcset,
        "reads_mac": reads_mac,
        "delays_branch_vi": delays_branch_vi,
    }


def _lower_branch_info(pc: int, lo: int, hi: int, code_size: int) -> Optional[Tuple[str, str]]:
    """Return (kind, code_or_target) if lower instruction is a branch."""
    if hi & 0x80000000 or lo in (0, 0x8000033C):
        return None
    op_hi = (lo >> 25) & 0x7F
    imm11 = _sign_extend(lo & 0x7FF, 11)
    target = (pc + 8 + imm11 * 8) & 0x3FF8
    if code_size > 0 and target >= code_size:
        target = target % code_size
    is_reg = (lo >> 11) & 0xF
    it_reg = (lo >> 16) & 0xF
    if op_hi == 0x20:  # B
        return ("B", f"0x{target:04X}")
    if op_hi == 0x21:  # BAL
        ret_addr = ((pc + 16) // 8) & 0x7FF
        return ("BAL", f"{it_reg}:{ret_addr}:0x{target:04X}")
    if op_hi == 0x24:  # JR
        return ("JR", str(is_reg))
    if op_hi == 0x25:  # JALR
        ret_addr = ((pc + 16) // 8) & 0x7FF
        return ("JALR", f"{it_reg}:{ret_addr}:{is_reg}")
    if op_hi == 0x28:  # IBEQ
        return ("COND", f"((int16_t)vi[{is_reg}] == (int16_t)vi[{it_reg}]):0x{target:04X}")
    if op_hi == 0x29:  # IBNE
        return ("COND", f"((int16_t)vi[{is_reg}] != (int16_t)vi[{it_reg}]):0x{target:04X}")
    if op_hi == 0x2C:  # IBLTZ
        return ("COND", f"((int16_t)vi[{is_reg}] < 0):0x{target:04X}")
    if op_hi == 0x2D:  # IBGTZ
        return ("COND", f"((int16_t)vi[{is_reg}] > 0):0x{target:04X}")
    if op_hi == 0x2E:  # IBLEZ
        return ("COND", f"((int16_t)vi[{is_reg}] <= 0):0x{target:04X}")
    if op_hi == 0x2F:  # IBGEZ
        return ("COND", f"((int16_t)vi[{is_reg}] >= 0):0x{target:04X}")
    return None


def _emit_upper(hi: int, need_mac: bool) -> str:
    op = hi & 0x3F
    dest = (hi >> 21) & 0xF
    ft = (hi >> 16) & 0x1F
    fs = (hi >> 11) & 0x1F
    fd = (hi >> 6) & 0x1F

    def st_vf(reg: int, expr: str, is_fmac: bool = True) -> str:
        if need_mac and is_fmac:
            if reg == 0:
                return f"vuAotQueueMacOnly({expr}, {dest}, cycles + 4u, mac_q);"
            return f"vuAotStoreVfQueueMac(vf[{reg}], {expr}, {dest}, cycles + 4u, mac_q);"
        if reg == 0:
            return ""
        return f"vuAotStoreVf(vf[{reg}], {expr}, {dest});"

    def st_acc(expr: str) -> str:
        if need_mac:
            return f"vuAotStoreVfQueueMac(acc, {expr}, {dest}, cycles + 4u, mac_q);"
        return f"vuAotStoreVf(acc, {expr}, {dest});"

    if op >= 0x3C:
        sp = (hi & 3) | ((hi >> 4) & 0x7C)
        if sp in (0x2F, 0x30):
            return ""
        if 0x00 <= sp <= 0x03:
            return st_acc(f"_mm_add_ps(vf[{fs}], vuBc<{sp & 3}>(vf[{ft}]))")
        if 0x04 <= sp <= 0x07:
            return st_acc(f"_mm_sub_ps(vf[{fs}], vuBc<{sp & 3}>(vf[{ft}]))")
        if 0x08 <= sp <= 0x0B:
            return st_acc(f"_mm_add_ps(acc, _mm_mul_ps(vf[{fs}], vuBc<{sp & 3}>(vf[{ft}])))")
        if 0x0C <= sp <= 0x0F:
            return st_acc(f"_mm_sub_ps(acc, _mm_mul_ps(vf[{fs}], vuBc<{sp & 3}>(vf[{ft}])))")
        if 0x10 <= sp <= 0x13:
            scales = ("1.0f", "0.0625f", "0.000244140625f", "0.000030517578125f")
            return st_vf(ft, f"_mm_mul_ps(_mm_cvtepi32_ps(_mm_castps_si128(vf[{fs}])), _mm_set1_ps({scales[sp & 3]}))", False)
        if 0x14 <= sp <= 0x17:
            scales = ("1.0f", "16.0f", "4096.0f", "32768.0f")
            return st_vf(ft, f"_mm_castsi128_ps(_mm_cvttps_epi32(_mm_mul_ps(vf[{fs}], _mm_set1_ps({scales[sp & 3]}))))", False)
        if 0x18 <= sp <= 0x1B:
            return st_acc(f"_mm_mul_ps(vf[{fs}], vuBc<{sp & 3}>(vf[{ft}]))")
        if sp == 0x1C:
            return st_acc(f"_mm_mul_ps(vf[{fs}], _mm_set1_ps(q))")
        if sp == 0x1D:
            return st_vf(ft, f"_mm_andnot_ps(_mm_set1_ps(-0.0f), vf[{fs}])", False)
        if sp == 0x1E:
            return st_acc(f"_mm_mul_ps(vf[{fs}], _mm_set1_ps(i_reg))")
        if sp == 0x1F:
            return f"working_clip = vuAotClip(vf[{fs}], vf[{ft}], working_clip); vuPushFlag(clip_q, cycles + 4u, working_clip);"
        if sp == 0x20:
            return st_acc(f"_mm_add_ps(vf[{fs}], _mm_set1_ps(q))")
        if sp == 0x21:
            return st_acc(f"_mm_add_ps(acc, _mm_mul_ps(vf[{fs}], _mm_set1_ps(q)))")
        if sp == 0x22:
            return st_acc(f"_mm_add_ps(vf[{fs}], _mm_set1_ps(i_reg))")
        if sp == 0x23:
            return st_acc(f"_mm_add_ps(acc, _mm_mul_ps(vf[{fs}], _mm_set1_ps(i_reg)))")
        if sp == 0x24:
            return st_acc(f"_mm_sub_ps(vf[{fs}], _mm_set1_ps(q))")
        if sp == 0x25:
            return st_acc(f"_mm_sub_ps(acc, _mm_mul_ps(vf[{fs}], _mm_set1_ps(q)))")
        if sp == 0x26:
            return st_acc(f"_mm_sub_ps(vf[{fs}], _mm_set1_ps(i_reg))")
        if sp == 0x27:
            return st_acc(f"_mm_sub_ps(acc, _mm_mul_ps(vf[{fs}], _mm_set1_ps(i_reg)))")
        if sp == 0x28:
            return st_acc(f"_mm_add_ps(vf[{fs}], vf[{ft}])")
        if sp == 0x29:
            return st_acc(f"_mm_add_ps(acc, _mm_mul_ps(vf[{fs}], vf[{ft}]))")
        if sp == 0x2A:
            return st_acc(f"_mm_mul_ps(vf[{fs}], vf[{ft}])")
        if sp == 0x2C:
            return st_acc(f"_mm_sub_ps(vf[{fs}], vf[{ft}])")
        if sp == 0x2D:
            return st_acc(f"_mm_sub_ps(acc, _mm_mul_ps(vf[{fs}], vf[{ft}]))")
        if sp == 0x2E:
            if need_mac:
                return f"vuAotOpmulaQueueMac(acc, vf[{fs}], vf[{ft}], cycles + 4u, mac_q);"
            return f"vuAotOpmula(acc, vf[{fs}], vf[{ft}]);"
        raise ValueError(f"unhandled upper sp 0x{sp:02X}")

    if 0x00 <= op <= 0x03:
        return st_vf(fd, f"_mm_add_ps(vf[{fs}], vuBc<{op & 3}>(vf[{ft}]))")
    if 0x04 <= op <= 0x07:
        return st_vf(fd, f"_mm_sub_ps(vf[{fs}], vuBc<{op & 3}>(vf[{ft}]))")
    if 0x08 <= op <= 0x0B:
        return st_vf(fd, f"_mm_add_ps(acc, _mm_mul_ps(vf[{fs}], vuBc<{op & 3}>(vf[{ft}])))")
    if 0x0C <= op <= 0x0F:
        return st_vf(fd, f"_mm_sub_ps(acc, _mm_mul_ps(vf[{fs}], vuBc<{op & 3}>(vf[{ft}])))")
    if 0x10 <= op <= 0x13:
        return st_vf(fd, f"_mm_max_ps(vf[{fs}], vuBc<{op & 3}>(vf[{ft}]))", False)
    if 0x14 <= op <= 0x17:
        return st_vf(fd, f"_mm_min_ps(vf[{fs}], vuBc<{op & 3}>(vf[{ft}]))", False)
    if 0x18 <= op <= 0x1B:
        return st_vf(fd, f"_mm_mul_ps(vf[{fs}], vuBc<{op & 3}>(vf[{ft}]))")
    if op == 0x1C:
        return st_vf(fd, f"_mm_mul_ps(vf[{fs}], _mm_set1_ps(q))")
    if op == 0x1D:
        return st_vf(fd, f"_mm_max_ps(vf[{fs}], _mm_set1_ps(i_reg))", False)
    if op == 0x1E:
        return st_vf(fd, f"_mm_mul_ps(vf[{fs}], _mm_set1_ps(i_reg))")
    if op == 0x1F:
        return st_vf(fd, f"_mm_min_ps(vf[{fs}], _mm_set1_ps(i_reg))", False)
    if op == 0x20:
        return st_vf(fd, f"_mm_add_ps(vf[{fs}], _mm_set1_ps(q))")
    if op == 0x21:
        return st_vf(fd, f"_mm_add_ps(acc, _mm_mul_ps(vf[{fs}], _mm_set1_ps(q)))")
    if op == 0x22:
        return st_vf(fd, f"_mm_add_ps(vf[{fs}], _mm_set1_ps(i_reg))")
    if op == 0x23:
        return st_vf(fd, f"_mm_add_ps(acc, _mm_mul_ps(vf[{fs}], _mm_set1_ps(i_reg)))")
    if op == 0x24:
        return st_vf(fd, f"_mm_sub_ps(vf[{fs}], _mm_set1_ps(q))")
    if op == 0x25:
        return st_vf(fd, f"_mm_sub_ps(acc, _mm_mul_ps(vf[{fs}], _mm_set1_ps(q)))")
    if op == 0x26:
        return st_vf(fd, f"_mm_sub_ps(vf[{fs}], _mm_set1_ps(i_reg))")
    if op == 0x27:
        return st_vf(fd, f"_mm_sub_ps(acc, _mm_mul_ps(vf[{fs}], _mm_set1_ps(i_reg)))")
    if op == 0x28:
        return st_vf(fd, f"_mm_add_ps(vf[{fs}], vf[{ft}])")
    if op == 0x29:
        return st_vf(fd, f"_mm_add_ps(acc, _mm_mul_ps(vf[{fs}], vf[{ft}]))")
    if op == 0x2A:
        return st_vf(fd, f"_mm_mul_ps(vf[{fs}], vf[{ft}])")
    if op == 0x2B:
        return st_vf(fd, f"_mm_max_ps(vf[{fs}], vf[{ft}])", False)
    if op == 0x2C:
        return st_vf(fd, f"_mm_sub_ps(vf[{fs}], vf[{ft}])")
    if op == 0x2D:
        return st_vf(fd, f"_mm_sub_ps(acc, _mm_mul_ps(vf[{fs}], vf[{ft}]))")
    if op == 0x2E:
        if need_mac:
            if fd == 0:
                return f"vuAotOpmsubMacOnly(acc, vf[{fs}], vf[{ft}], cycles + 4u, mac_q);"
            return f"vuAotOpmsubQueueMac(vf[{fd}], acc, vf[{fs}], vf[{ft}], cycles + 4u, mac_q);"
        return "" if fd == 0 else f"vuAotOpmsub(vf[{fd}], acc, vf[{fs}], vf[{ft}]);"
    if op == 0x2F:
        return st_vf(fd, f"_mm_min_ps(vf[{fs}], vf[{ft}])", False)
    raise ValueError(f"unhandled upper op 0x{op:02X}")


def _emit_lower_nonbranch(lo: int, hi: int, shadow_reg: int, vi_type: str = "int32_t") -> str:
    if hi & 0x80000000:
        return f"i_reg = vuBitsToFloat(0x{lo:08X}u);"
    if lo in (0, 0x8000033C):
        return ""
    op_hi = (lo >> 25) & 0x7F
    dest = (lo >> 21) & 0xF
    vf_s = (lo >> 11) & 0x1F
    vf_t = (lo >> 16) & 0x1F
    vi_s = vf_s & 0xF
    vi_t = vf_t & 0xF
    vi_d = (lo >> 6) & 0xF
    imm11 = _sign_extend(lo & 0x7FF, 11)

    def vfr(r: int) -> str:
        return "_sh" if (shadow_reg != 0 and r == shadow_reg) else f"vf[{r}]"

    def cast_vi(expr: str) -> str:
        return f"({vi_type})((int16_t)({expr}))"

    if op_hi == 0x00:  # LQ
        if vf_t == 0:
            return ""
        return f"vuAotStoreVf(vf[{vf_t}], _mm_loadu_ps((const float*)(vuData + (((uint32_t)((int16_t)vi[{vi_s}] + ({imm11})) * 16u) & dataMask))), {dest});"
    if op_hi == 0x01:  # SQ
        return f"vuAotStoreMem(vuData + (((uint32_t)((int16_t)vi[{vi_t}] + ({imm11})) * 16u) & dataMask), {vfr(vf_s)}, {dest});"
    if op_hi == 0x04:  # ILW
        if vi_t == 0:
            return ""
        comp = _dest_comp_first(dest)
        return f"vi[{vi_t}] = ({vi_type})vuAotLoadI16(vuData + (((uint32_t)((int16_t)vi[{vi_s}] + ({imm11})) * 16u) & dataMask) + {comp * 4});"
    if op_hi == 0x05:  # ISW
        return f"vuAotStoreI16(vuData + (((uint32_t)((int16_t)vi[{vi_s}] + ({imm11})) * 16u) & dataMask), (uint16_t)vi[{vi_t}], {dest});"
    if op_hi == 0x08:  # IADDIU
        if vi_t == 0:
            return ""
        imm15 = (lo & 0x7FF) | (((lo >> 21) & 0xF) << 11)
        return f"vi[{vi_t}] = {cast_vi(f'(uint16_t)vi[{vi_s}] + {imm15}u')};"
    if op_hi == 0x09:  # ISUBIU
        if vi_t == 0:
            return ""
        imm15 = (lo & 0x7FF) | (((lo >> 21) & 0xF) << 11)
        return f"vi[{vi_t}] = {cast_vi(f'(uint16_t)vi[{vi_s}] - {imm15}u')};"
    if op_hi == 0x10:  # FCEQ
        return f"vuCommitFlag(clip, clip_q, cycles); vi[1] = ({vi_type})(((clip & 0xFFFFFFu) == 0x{lo & 0xFFFFFF:06X}u) ? 1 : 0);"
    if op_hi == 0x11:  # FCSET
        return f"working_clip = 0x{lo & 0xFFFFFF:06X}u; vuPushFlagFcset(clip_q, cycles, cycles + 4u, working_clip);"
    if op_hi == 0x12:  # FCAND
        return f"vuCommitFlag(clip, clip_q, cycles); vi[1] = ({vi_type})(((clip & 0x{lo & 0xFFFFFF:06X}u) != 0u) ? 1 : 0);"
    if op_hi == 0x13:  # FCOR
        return f"vuCommitFlag(clip, clip_q, cycles); vi[1] = ({vi_type})((((clip | 0x{lo & 0xFFFFFF:06X}u) & 0xFFFFFFu) == 0xFFFFFFu) ? 1 : 0);"
    if op_hi == 0x1A:  # FMAND
        return "" if vi_t == 0 else f"vuCommitFlag(mac, mac_q, cycles); vi[{vi_t}] = ({vi_type})(mac & (uint32_t)(uint16_t)vi[{vi_s}]);"
    if op_hi == 0x1B:  # FMOR
        return "" if vi_t == 0 else f"vuCommitFlag(mac, mac_q, cycles); vi[{vi_t}] = ({vi_type})(mac | (uint32_t)(uint16_t)vi[{vi_s}]);"
    if op_hi == 0x1C:  # FCGET
        return "" if vi_t == 0 else f"vuCommitFlag(clip, clip_q, cycles); vi[{vi_t}] = ({vi_type})(clip & 0x0FFFu);"
    if op_hi == 0x40:
        op_lo = lo & 0x3F
        if op_lo >= 0x3C:
            sp = (lo & 3) | ((lo >> 4) & 0x7C)
            if sp == 0x30:  # MOVE
                return "" if vf_t == 0 else f"vuAotStoreVf(vf[{vf_t}], {vfr(vf_s)}, {dest});"
            if sp == 0x31:  # MR32
                return "" if vf_t == 0 else f"vuAotStoreVf(vf[{vf_t}], _mm_shuffle_ps({vfr(vf_s)}, {vfr(vf_s)}, _MM_SHUFFLE(0,3,2,1)), {dest});"
            if sp == 0x34:  # LQI
                parts = []
                if vf_t != 0:
                    parts.append(f"vuAotStoreVf(vf[{vf_t}], _mm_loadu_ps((const float*)(vuData + (((uint32_t)(uint16_t)vi[{vi_s}] * 16u) & dataMask))), {dest});")
                if vi_s != 0:
                    parts.append(f"vi[{vi_s}] = {cast_vi(f'(uint16_t)vi[{vi_s}] + 1u')};")
                return " ".join(parts)
            if sp == 0x35:  # SQI
                parts = [f"vuAotStoreMem(vuData + (((uint32_t)(uint16_t)vi[{vi_t}] * 16u) & dataMask), {vfr(vf_s)}, {dest});"]
                if vi_t != 0:
                    parts.append(f"vi[{vi_t}] = {cast_vi(f'(uint16_t)vi[{vi_t}] + 1u')};")
                return " ".join(parts)
            if sp == 0x36:  # LQD
                parts = []
                if vi_s != 0:
                    parts.append(f"vi[{vi_s}] = {cast_vi(f'(uint16_t)vi[{vi_s}] - 1u')};")
                if vf_t != 0:
                    parts.append(f"vuAotStoreVf(vf[{vf_t}], _mm_loadu_ps((const float*)(vuData + (((uint32_t)(uint16_t)vi[{vi_s}] * 16u) & dataMask))), {dest});")
                return " ".join(parts)
            if sp == 0x37:  # SQD
                parts = []
                if vi_t != 0:
                    parts.append(f"vi[{vi_t}] = {cast_vi(f'(uint16_t)vi[{vi_t}] - 1u')};")
                parts.append(f"vuAotStoreMem(vuData + (((uint32_t)(uint16_t)vi[{vi_t}] * 16u) & dataMask), {vfr(vf_s)}, {dest});")
                return " ".join(parts)
            if sp == 0x38:  # DIV
                fsf = (lo >> 21) & 3
                ftf = (lo >> 23) & 3
                return f"q_pend = vuAotDiv(vuLane<{fsf}>({vfr(vf_s)}), vuLane<{ftf}>({vfr(vf_t)})); q_rdy = cycles + 7u;"
            if sp == 0x39:  # SQRT
                ftf = (lo >> 23) & 3
                return f"q_pend = std::sqrt(std::fabs(vuLane<{ftf}>({vfr(vf_t)}))); q_rdy = cycles + 7u;"
            if sp == 0x3A:  # RSQRT
                fsf = (lo >> 21) & 3
                ftf = (lo >> 23) & 3
                return f"q_pend = vuAotDiv(vuLane<{fsf}>({vfr(vf_s)}), std::sqrt(std::fabs(vuLane<{ftf}>({vfr(vf_t)})))); q_rdy = cycles + 13u;"
            if sp in (0x3B, 0x7B):  # WAITQ / WAITP (stalls handled in pre-pair sync)
                return ""
            if sp == 0x3C:  # MTIR
                if vi_t == 0:
                    return ""
                comp = (lo >> 21) & 3
                return f"vi[{vi_t}] = ({vi_type})vuAotMtir<{comp}>({vfr(vf_s)});"
            if sp == 0x3D:  # MFIR
                return "" if vf_t == 0 else f"vuAotStoreVf(vf[{vf_t}], vuAotMfir(vi[{vi_s}]), {dest});"
            if sp == 0x64:  # MFP
                return "" if vf_t == 0 else f"vuCommitP(p, p_q, cycles); vuAotStoreVf(vf[{vf_t}], _mm_set1_ps(p), {dest});"
            if sp == 0x68:  # XTOP
                return "" if vi_t == 0 else f"vi[{vi_t}] = ({vi_type})(s.top & 0x3FFu);"
            if sp == 0x69:  # XITOP
                return "" if vi_t == 0 else f"vi[{vi_t}] = ({vi_type})(s.itop & 0x3FFu);"
            if sp == 0x6C:  # XGKICK
                return f"xgkick(xgCtx, (uint32_t)(uint16_t)vi[{vi_s}]);"
            if sp == 0x78:  # ESQRT
                comp = (lo >> 21) & 3
                return f"vuPushP(p_q, cycles, 12u, std::sqrt(std::fabs(vuLane<{comp}>({vfr(vf_s)}))));"
            if sp == 0x79:  # ERSQRT
                comp = (lo >> 21) & 3
                return f"vuPushP(p_q, cycles, 18u, vuAotDiv(1.0f, std::sqrt(std::fabs(vuLane<{comp}>({vfr(vf_s)})))));"
            if sp == 0x7A:  # ERCPR
                comp = (lo >> 21) & 3
                return f"vuPushP(p_q, cycles, 12u, vuAotDiv(1.0f, vuLane<{comp}>({vfr(vf_s)})));"
            if sp == 0x7C:  # ESIN
                comp = (lo >> 21) & 3
                return f"vuPushP(p_q, cycles, 29u, vuAotEsin(vuLane<{comp}>({vfr(vf_s)})));"
            raise ValueError(f"unhandled L1SP 0x{sp:02X}")
        if op_lo == 0x30:  # IADD
            return "" if vi_d == 0 else f"vi[{vi_d}] = {cast_vi(f'(uint16_t)vi[{vi_s}] + (uint16_t)vi[{vi_t}]')};"
        if op_lo == 0x31:  # ISUB
            return "" if vi_d == 0 else f"vi[{vi_d}] = {cast_vi(f'(uint16_t)vi[{vi_s}] - (uint16_t)vi[{vi_t}]')};"
        if op_lo == 0x32:  # IADDI
            if vi_t == 0:
                return ""
            imm5 = _sign_extend((lo >> 6) & 0x1F, 5)
            return f"vi[{vi_t}] = {cast_vi(f'(int16_t)vi[{vi_s}] + ({imm5})')};"
        if op_lo == 0x34:  # IAND
            return "" if vi_d == 0 else f"vi[{vi_d}] = {cast_vi(f'(uint16_t)vi[{vi_s}] & (uint16_t)vi[{vi_t}]')};"
        if op_lo == 0x35:  # IOR
            return "" if vi_d == 0 else f"vi[{vi_d}] = {cast_vi(f'(uint16_t)vi[{vi_s}] | (uint16_t)vi[{vi_t}]')};"
    raise ValueError(f"unhandled lower 0x{lo:08X}")


def _emit_pair_body(hi: int, lo: int, need_mac: bool, vi_type: str = "int32_t") -> List[str]:
    """Emit C++ statements for one non-branch VU instruction pair (upper + lower)."""
    u_wr = _upper_vf_write_reg(hi)
    l_rd = _lower_reads_vf(lo, hi)
    l_wr = _lower_writes_vf(lo, hi)
    shadow = u_wr if (u_wr != 0 and u_wr in l_rd) else 0
    suppress_lower = (u_wr != 0 and l_wr == u_wr)

    u_code = _emit_upper(hi, need_mac)
    l_code = "" if suppress_lower else _emit_lower_nonbranch(lo, hi, shadow, vi_type=vi_type)

    out: List[str] = []
    if shadow != 0:
        out.append(f"{{ __m128 _sh = vf[{shadow}]; {u_code} {l_code} }}")
    else:
        if u_code:
            out.append(u_code)
        if l_code:
            out.append(l_code)
    return out


def _emit_pre_pair_sync(usage: Dict[str, object], static_stall: Optional[int], track_dyn: bool) -> List[str]:
    """Emit pre-issue stall & pipeline commit statements at the start of an instruction pair."""
    stmts: List[str] = []
    if static_stall is not None:
        if static_stall > 0:
            stmts.append(f"cycles += {static_stall}u;")
    else:
        checks: List[str] = []
        for r, m in usage["vf_r"]:  # type: ignore[index]
            for c in range(4):
                if m & (8 >> c):
                    checks.append(f"vfr[{r}][{c}]")
        vi_rm: int = usage["vi_r"]  # type: ignore[assignment]
        for r in range(1, 16):
            if vi_rm & (1 << r):
                checks.append(f"vir[{r}]")
        acc_rm: int = usage["acc_r"]  # type: ignore[assignment]
        for c in range(4):
            if acc_rm & (8 >> c):
                checks.append(f"accr[{c}]")
        for expr in checks:
            stmts.append(f"if ({expr} > cycles) cycles = {expr};")

    if usage["wait_q"] or int(usage["fdiv_lat"]) > 0:  # type: ignore[arg-type]
        stmts.append("if (q_rdy != 0u) { if (cycles < q_rdy) cycles = q_rdy; q = q_pend; q_rdy = 0u; }")
    elif usage["reads_q"]:
        stmts.append("if (q_rdy != 0u && cycles >= q_rdy) { q = q_pend; q_rdy = 0u; }")

    if usage["wait_p"]:
        stmts.append("vuWaitP(p, p_q, cycles);")
    elif int(usage["efu_lat"]) > 0:  # type: ignore[arg-type]
        stmts.append("vuWaitEfuRes(p, p_q, cycles);")

    return stmts


def _emit_post_pair_track(usage: Dict[str, object], track_dyn: bool) -> List[str]:
    """Emit dynamic VF/VI/ACC readiness updates for pairs inside a multi-path stall window."""
    if not track_dyn:
        return ["++cycles;"]
    stmts: List[str] = []
    for r, m, lat in usage["vf_w"]:  # type: ignore[index]
        for c in range(4):
            if m & (8 >> c):
                stmts.append(f"vfr[{r}][{c}] = cycles + {lat}u;")
    for r, lat in usage["vi_w"]:  # type: ignore[index]
        stmts.append(f"vir[{r}] = cycles + {lat}u;")
    acc_wm: int = usage["acc_w"]  # type: ignore[assignment]
    for c in range(4):
        if acc_wm & (8 >> c):
            stmts.append(f"accr[{c}] = cycles + 1u;")
    stmts.append("++cycles;")
    return stmts


def _analyze_program_cfg(
    pairs: Sequence[Tuple[int, int]],
    usages: Sequence[Dict[str, object]],
    code_size: int,
    extra_entry_pcs: Optional[Set[int]],
) -> Tuple[Set[int], Dict[int, Set[int]], Set[int], List[bool], List[Optional[int]], Set[int]]:
    """Compute entry PCs, JR return sets, label targets, need_mac flags, and static RAW stalls."""
    n = len(pairs)
    entry_indices: Set[int] = {0}
    if n > 1:
        entry_indices.add(1)
    if extra_entry_pcs:
        for va in extra_entry_pcs:
            if 0 <= va < code_size and (va & 7) == 0:
                entry_indices.add(va // 8)

    # Heuristic subprogram starts: right after any E-bit or unconditional jump + delay slot.
    after_term = False
    for i, (lo, hi) in enumerate(pairs):
        if i >= 2:
            p_lo, p_hi = pairs[i - 2]
            p_br = _lower_branch_info((i - 2) * 8, p_lo, p_hi, code_size)
            if (p_hi & 0x40000000) or (p_br and p_br[0] in ("B", "JR")):
                after_term = True
        if after_term:
            entry_indices.add(i)
            if not _is_nop_pair(lo, hi):
                after_term = False
        if _is_xtop_or_xitop(lo, hi):
            entry_indices.add(i)

    bal_by_reg: Dict[int, Set[int]] = {}
    has_jalr_or_unknown_jr = False
    branch_target_indices: Set[int] = set()
    jr_regs_used: Set[int] = set()

    for i, (lo, hi) in enumerate(pairs):
        br = _lower_branch_info(i * 8, lo, hi, code_size)
        if not br:
            continue
        kind, arg = br
        if kind == "B":
            branch_target_indices.add(int(arg, 16) // 8)
        elif kind == "BAL":
            it_s, ret_s, tgt_s = arg.split(":")
            branch_target_indices.add(int(tgt_s, 16) // 8)
            if int(it_s) != 0:
                bal_by_reg.setdefault(int(it_s), set()).add(int(ret_s))
        elif kind == "COND":
            _, tgt_s = arg.split(":")
            branch_target_indices.add(int(tgt_s, 16) // 8)
        elif kind == "JR":
            jr_regs_used.add(int(arg))
        elif kind == "JALR":
            has_jalr_or_unknown_jr = True

    for r in jr_regs_used:
        if r not in bal_by_reg:
            has_jalr_or_unknown_jr = True

    if has_jalr_or_unknown_jr:
        all_idx = set(range(n))
        for r in jr_regs_used:
            bal_by_reg[r] = set(all_idx)

    jr_all_targets: Set[int] = set()
    for tgts in bal_by_reg.values():
        jr_all_targets |= tgts

    label_indices: Set[int] = (entry_indices | branch_target_indices | jr_all_targets) & set(range(n))

    # Build pair-level predecessor graph for accurate backward `need_mac` propagation.
    preds: List[Set[int]] = [set() for _ in range(n)]
    for i, (lo, hi) in enumerate(pairs):
        ebit = (hi & 0x40000000) != 0
        br = _lower_branch_info(i * 8, lo, hi, code_size)
        if br is not None:
            if i + 1 < n:
                preds[i + 1].add(i)
                if not ebit:
                    kind, arg = br
                    out_tgts: List[int] = []
                    if kind in ("B", "BAL"):
                        out_tgts.append(int(arg.split(":")[-1], 16) // 8)
                    elif kind == "COND":
                        out_tgts.append(int(arg.split(":")[-1], 16) // 8)
                        out_tgts.append(i + 2)
                    elif kind == "JR":
                        out_tgts.extend(bal_by_reg.get(int(arg), set()))
                    elif kind == "JALR":
                        out_tgts.extend(range(n))
                    for t in out_tgts:
                        if 0 <= t < n:
                            preds[t].add(i + 1)
        else:
            if ebit:
                if i + 1 < n:
                    preds[i + 1].add(i)
            else:
                # Note: if i is a delay slot of i-1, i-1 already wired i's outgoing edges,
                # except if i itself is also reachable directly.
                prev_br = _lower_branch_info((i - 1) * 8, pairs[i - 1][0], pairs[i - 1][1], code_size) if i > 0 else None
                prev_ebit = ((pairs[i - 1][1] & 0x40000000) != 0) if i > 0 else False
                if (prev_br is None and not prev_ebit) or (i in label_indices):
                    if i + 1 < n:
                        preds[i + 1].add(i)

    need_mac = [False] * n
    for i in range(n):
        if usages[i]["reads_mac"]:
            bfs = deque([(i, 0)])
            visited = {i}
            while bfs:
                cur, dist = bfs.popleft()
                need_mac[cur] = True
                if dist < 8:
                    for p in preds[cur]:
                        if p not in visited:
                            visited.add(p)
                            bfs.append((p, dist + 1))

    # Forward fixed-point RAW stall dataflow analysis.
    zero_state = (tuple([0] * 128), tuple([0] * 16), tuple([0] * 4))

    def step_pair(idx: int, st: Tuple[Tuple[int, ...], Tuple[int, ...], Tuple[int, ...]]) -> Tuple[int, Tuple[Tuple[int, ...], Tuple[int, ...], Tuple[int, ...]]]:
        vfr = list(st[0])
        vir = list(st[1])
        accr = list(st[2])
        u = usages[idx]
        stall = 0
        for r, m in u["vf_r"]:  # type: ignore[index]
            for c in range(4):
                if m & (8 >> c):
                    v = vfr[r * 4 + c]
                    if v > stall:
                        stall = v
        vi_rm: int = u["vi_r"]  # type: ignore[assignment]
        for r in range(1, 16):
            if vi_rm & (1 << r) and vir[r] > stall:
                stall = vir[r]
        acc_rm: int = u["acc_r"]  # type: ignore[assignment]
        for c in range(4):
            if acc_rm & (8 >> c) and accr[c] > stall:
                stall = accr[c]
        if stall:
            vfr = [x - stall if x > stall else 0 for x in vfr]
            vir = [x - stall if x > stall else 0 for x in vir]
            accr = [x - stall if x > stall else 0 for x in accr]
        for r, m, lat in u["vf_w"]:  # type: ignore[index]
            for c in range(4):
                if m & (8 >> c):
                    vfr[r * 4 + c] = lat
        for r, lat in u["vi_w"]:  # type: ignore[index]
            vir[r] = lat
        acc_wm: int = u["acc_w"]  # type: ignore[assignment]
        for c in range(4):
            if acc_wm & (8 >> c):
                accr[c] = 1
        vfr = [x - 1 if x > 1 else 0 for x in vfr]
        vir = [x - 1 if x > 1 else 0 for x in vir]
        accr = [x - 1 if x > 1 else 0 for x in accr]
        return stall, (tuple(vfr), tuple(vir), tuple(accr))

    seen_states: List[Set[Tuple[Tuple[int, ...], Tuple[int, ...], Tuple[int, ...]]]] = [set() for _ in range(n)]
    stalls_at: List[Set[int]] = [set() for _ in range(n)]
    work = deque()
    for e in entry_indices:
        if 0 <= e < n:
            seen_states[e].add(zero_state)
            work.append((e, zero_state))

    max_states_per_pc = 32
    aborted_dynamic = False
    while work:
        i, st = work.popleft()
        lo, hi = pairs[i]
        ebit = (hi & 0x40000000) != 0
        br = _lower_branch_info(i * 8, lo, hi, code_size)
        st1, nxt = step_pair(i, st)
        stalls_at[i].add(st1)
        if br is not None:
            if i + 1 < n:
                st2, nxt2 = step_pair(i + 1, nxt)
                stalls_at[i + 1].add(st2)
                if not ebit:
                    kind, arg = br
                    tgts: List[int] = []
                    if kind in ("B", "BAL"):
                        tgts.append(int(arg.split(":")[-1], 16) // 8)
                    elif kind == "COND":
                        tgts.append(int(arg.split(":")[-1], 16) // 8)
                        tgts.append(i + 2)
                    elif kind == "JR":
                        tgts.extend(bal_by_reg.get(int(arg), set()))
                    else:
                        aborted_dynamic = True
                        break
                    for t in tgts:
                        if 0 <= t < n and nxt2 not in seen_states[t]:
                            if len(seen_states[t]) >= max_states_per_pc:
                                aborted_dynamic = True
                                break
                            seen_states[t].add(nxt2)
                            work.append((t, nxt2))
                    if aborted_dynamic:
                        break
        else:
            if ebit:
                if i + 1 < n:
                    st2, _ = step_pair(i + 1, nxt)
                    stalls_at[i + 1].add(st2)
            else:
                if i + 1 < n and nxt not in seen_states[i + 1]:
                    if len(seen_states[i + 1]) >= max_states_per_pc:
                        aborted_dynamic = True
                        break
                    seen_states[i + 1].add(nxt)
                    work.append((i + 1, nxt))

    static_stalls: List[Optional[int]] = [0] * n
    dyn_track_writers: Set[int] = set()
    if aborted_dynamic:
        static_stalls = [None] * n
        dyn_track_writers = set(range(n))
    else:
        multi_indices = [i for i in range(n) if len(stalls_at[i]) > 1]
        for i in range(n):
            if len(stalls_at[i]) == 1:
                static_stalls[i] = next(iter(stalls_at[i]))
            elif len(stalls_at[i]) == 0:
                static_stalls[i] = 0
            else:
                static_stalls[i] = None
        for m_idx in multi_indices:
            bfs = deque([(m_idx, 0)])
            vis = {m_idx}
            while bfs:
                cur, dist = bfs.popleft()
                dyn_track_writers.add(cur)
                if dist < 4:
                    for p in preds[cur]:
                        if p not in vis:
                            vis.add(p)
                            bfs.append((p, dist + 1))

    return entry_indices, bal_by_reg, label_indices, need_mac, static_stalls, dyn_track_writers


def _generate_program_cpp(
    name: str,
    code: bytes,
    extra_entry_pcs: Optional[Set[int]] = None,
) -> Tuple[str, int, int]:
    """Generate a cycle-accurate native C++ function for one VU1 microprogram."""
    code_size = len(code)
    pair_count = code_size // 8
    code_hash = fnv1a64(code)

    pairs: List[Tuple[int, int]] = [
        struct.unpack_from("<II", code, i * 8) for i in range(pair_count)
    ]
    usages = [_decode_pair_usage(lo, hi) for lo, hi in pairs]

    entry_indices, bal_by_reg, label_indices, need_mac, static_stalls, dyn_track_writers = _analyze_program_cfg(
        pairs, usages, code_size, extra_entry_pcs
    )
    need_dyn_arrays = any(s is None for s in static_stalls)

    lines: List[str] = [
        f"static void vu1_aot_{name}(VU1State &s, uint8_t *vuData, uint32_t dataSize, uint32_t startPC, void (*xgkick)(void *, uint32_t), void *xgCtx, bool *outHandled = nullptr)",
        "{",
        "    if (outHandled) *outHandled = true;",
        "    alignas(16) __m128 vf[32];",
        "    for (int r = 0; r < 32; ++r) vf[r] = _mm_loadu_ps(s.vf[r]);",
        "    vf[0] = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);",
        "    __m128 acc = _mm_loadu_ps(s.acc);",
        "    int32_t vi[16];",
        "    for (int r = 0; r < 16; ++r) vi[r] = s.vi[r];",
        "    vi[0] = 0;",
        "    float q = s.q, q_pend = s.q, p = s.p, i_reg = s.i;",
        "    uint64_t q_rdy = 0u;",
        "    VuPQueue p_q{};",
        "    uint32_t clip = s.clip, working_clip = s.clip, mac = s.mac;",
        "    VuFlagQueue mac_q{}, clip_q{};",
        "    const uint32_t dataMask = dataSize - 1u;",
        "    uint32_t targetPc = startPC & 0x3FF8u;",
        "    uint64_t cycles = 0u;",
        "    (void)vuData; (void)dataMask; (void)xgkick; (void)xgCtx;",
        "    (void)q; (void)q_pend; (void)q_rdy; (void)p; (void)p_q; (void)i_reg;",
        "    (void)clip; (void)working_clip; (void)clip_q; (void)mac; (void)mac_q;",
    ]
    if need_dyn_arrays:
        lines.append("    uint64_t vfr[32][4]{}; uint64_t vir[16]{}; uint64_t accr[4]{};")
        lines.append("    (void)vfr; (void)vir; (void)accr;")

    lines.append("")
    lines.append("    switch (targetPc) {")
    for idx in sorted(entry_indices):
        if 0 <= idx < pair_count:
            pc = idx * 8
            lines.append(f"    case 0x{pc:04X}u: goto L_{pc:04X};")
    lines.append("    default: if (outHandled) *outHandled = false; return;")
    lines.append("    }")
    lines.append("")

    for reg, ret_set in sorted(bal_by_reg.items()):
        valid_rets = sorted(idx for idx in ret_set if 0 <= idx < pair_count)
        if not valid_rets:
            continue
        lines.append(f"jr_dispatch_{reg}:")
        lines.append("    switch (targetPc) {")
        for idx in valid_rets:
            pc = idx * 8
            lines.append(f"    case 0x{pc:04X}u: goto L_{pc:04X};")
        lines.append("    default: goto vu_exit;")
        lines.append("    }")
        lines.append("")

    def emit_full_nonbranch(idx: int, indent: str) -> None:
        lo_i, hi_i = pairs[idx]
        for st in _emit_pre_pair_sync(usages[idx], static_stalls[idx], idx in dyn_track_writers):
            lines.append(f"{indent}{st}")
        for st in _emit_pair_body(hi_i, lo_i, need_mac[idx]):
            lines.append(f"{indent}{st}")
        for st in _emit_post_pair_track(usages[idx], idx in dyn_track_writers):
            lines.append(f"{indent}{st}")

    skip_next = False
    for i in range(pair_count):
        if skip_next:
            skip_next = False
            if i not in label_indices:
                continue
        pc = i * 8
        lo, hi = pairs[i]
        ebit = (hi & 0x40000000) != 0
        br = _lower_branch_info(pc, lo, hi, code_size)

        if i in label_indices:
            lines.append(f"L_{pc:04X}:")

        if br is not None:
            kind, arg = br
            for st in _emit_pre_pair_sync(usages[i], static_stalls[i], i in dyn_track_writers):
                lines.append(f"    {st}")
            u_code = _emit_upper(hi, need_mac[i])
            if u_code:
                lines.append(f"    {u_code}")

            if kind == "B":
                tgt_hex = arg
                for st in _emit_post_pair_track(usages[i], i in dyn_track_writers):
                    lines.append(f"    {st}")
                if i + 1 < pair_count:
                    emit_full_nonbranch(i + 1, "    ")
                if ebit:
                    lines.append(f"    s.pc = 0x{((pc + 16) & 0x3FF8):04X}u; goto vu_exit;")
                else:
                    lines.append(f"    goto L_{tgt_hex[2:]};")
                skip_next = True
            elif kind == "BAL":
                it_s, ret_s, tgt_hex = arg.split(":")
                if int(it_s) != 0:
                    lines.append(f"    vi[{it_s}] = {ret_s};")
                for st in _emit_post_pair_track(usages[i], i in dyn_track_writers):
                    lines.append(f"    {st}")
                if i + 1 < pair_count:
                    emit_full_nonbranch(i + 1, "    ")
                if ebit:
                    lines.append(f"    s.pc = 0x{((pc + 16) & 0x3FF8):04X}u; goto vu_exit;")
                else:
                    lines.append(f"    goto L_{tgt_hex[2:]};")
                skip_next = True
            elif kind == "JR":
                is_s = arg
                lines.append(f"    targetPc = ((uint32_t)(uint16_t)vi[{is_s}] * 8u) & 0x3FF8u;")
                for st in _emit_post_pair_track(usages[i], i in dyn_track_writers):
                    lines.append(f"    {st}")
                if i + 1 < pair_count:
                    emit_full_nonbranch(i + 1, "    ")
                if ebit:
                    lines.append("    s.pc = targetPc; goto vu_exit;")
                else:
                    lines.append(f"    goto jr_dispatch_{is_s};")
                skip_next = True
            elif kind == "JALR":
                it_s, ret_s, is_s = arg.split(":")
                lines.append(f"    targetPc = ((uint32_t)(uint16_t)vi[{is_s}] * 8u) & 0x3FF8u;")
                if int(it_s) != 0:
                    lines.append(f"    vi[{it_s}] = {ret_s};")
                for st in _emit_post_pair_track(usages[i], i in dyn_track_writers):
                    lines.append(f"    {st}")
                if i + 1 < pair_count:
                    emit_full_nonbranch(i + 1, "    ")
                if ebit:
                    lines.append("    s.pc = targetPc; goto vu_exit;")
                else:
                    lines.append(f"    goto jr_dispatch_{is_s};")
                skip_next = True
            elif kind == "COND":
                cond_expr, tgt_hex = arg.split(":")
                lines.append("    {")
                lines.append(f"        const bool _take = {cond_expr};")
                for st in _emit_post_pair_track(usages[i], i in dyn_track_writers):
                    lines.append(f"        {st}")
                if i + 1 < pair_count:
                    emit_full_nonbranch(i + 1, "        ")
                if ebit:
                    lines.append(f"        s.pc = _take ? 0x{tgt_hex[2:]}u : 0x{((pc + 16) & 0x3FF8):04X}u; goto vu_exit;")
                    lines.append("    }")
                    skip_next = True
                elif (i + 1) not in label_indices:
                    lines.append(f"        if (_take) goto L_{tgt_hex[2:]};")
                    lines.append("    }")
                    skip_next = True
                else:
                    lines.append(f"        if (_take) goto L_{tgt_hex[2:]};")
                    if i + 2 < pair_count:
                        label_indices.add(i + 2)
                        lines.append(f"        goto L_{(i + 2) * 8:04X};")
                    else:
                        lines.append("        goto vu_exit;")
                    lines.append("    }")
        else:
            emit_full_nonbranch(i, "    ")
            if ebit:
                if i + 1 < pair_count:
                    emit_full_nonbranch(i + 1, "    ")
                lines.append(f"    s.pc = 0x{((pc + 16) & 0x3FF8):04X}u; goto vu_exit;")
                skip_next = True

    lines.extend([
        "vu_exit:",
        "    if (q_rdy != 0u) { q = q_pend; q_rdy = 0u; }",
        "    vuFlushP(p, p_q);",
        "    vuFlushFlag(mac, mac_q);",
        "    vuFlushFlag(clip, clip_q);",
        "    for (int r = 1; r < 32; ++r) _mm_storeu_ps(s.vf[r], vf[r]);",
        "    s.vf[0][0] = 0.0f; s.vf[0][1] = 0.0f; s.vf[0][2] = 0.0f; s.vf[0][3] = 1.0f;",
        "    _mm_storeu_ps(s.acc, acc);",
        "    for (int r = 1; r < 16; ++r) s.vi[r] = vi[r];",
        "    s.vi[0] = 0;",
        "    s.q = q; s.p = p; s.i = i_reg; s.clip = clip; s.mac = mac;",
        "    s.cycles += cycles;",
        "}",
        "",
    ])
    return "\n".join(lines), code_hash, code_size


def _generate_vu0_program_cpp(
    name: str,
    code: bytes,
    extra_entry_pcs: Optional[Set[int]] = None,
) -> Optional[Tuple[str, int, int]]:
    """Generate an in-place R5900Context native C++ function for a simple VU0 microprogram."""
    code_size = len(code)
    pair_count = code_size // 8
    if pair_count == 0:
        return None
    code_hash = fnv1a64(code)
    pairs: List[Tuple[int, int]] = [
        struct.unpack_from("<II", code, i * 8) for i in range(pair_count)
    ]

    # Verify straight-line / simple VU0 subset (no XGKICK/EFU; operates directly on ctx->vu0_vf).
    for i, (lo, hi) in enumerate(pairs):
        if _lower_branch_info(i * 8, lo, hi, code_size) is not None:
            return None
        u = _decode_pair_usage(lo, hi)
        if u["reads_q"] or int(u["fdiv_lat"]) > 0 or int(u["efu_lat"]) > 0 or u["reads_mac"] or u["reads_clip"] or u["writes_clip"]:  # type: ignore[arg-type]
            return None

    entries: Set[int] = {0}
    if pair_count > 1:
        entries.add(1)
    if extra_entry_pcs:
        for va in extra_entry_pcs:
            if 0 <= va < code_size and (va & 7) == 0:
                entries.add(va // 8)
    after_e = False
    for i, (lo, hi) in enumerate(pairs):
        if i >= 2 and (pairs[i - 2][1] & 0x40000000):
            after_e = True
        if after_e:
            entries.add(i)
            if not _is_nop_pair(lo, hi):
                after_e = False

    lines: List[str] = [
        f"static bool vu0_aot_{name}(R5900Context *ctx, uint32_t startPC)",
        "{",
        "    __m128 *vf = ctx->vu0_vf;",
        "    vf[0] = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);",
        "    __m128 &acc = ctx->vu0_acc;",
        "    uint16_t *vi = ctx->vi;",
        "    vi[0] = 0;",
        "    float &i_reg = ctx->vu0_i;",
        "    uint32_t endPc = startPC & 0xFF8u;",
        "    (void)acc; (void)vi; (void)i_reg;",
        "    switch (endPc) {",
    ]
    for idx in sorted(entries):
        if 0 <= idx < pair_count:
            lines.append(f"    case 0x{idx * 8:04X}u: goto L0_{idx * 8:04X};")
    lines.append("    default: return false;")
    lines.append("    }")

    skip_next = False
    for i in range(pair_count):
        if skip_next:
            skip_next = False
            if i not in entries:
                continue
        pc = i * 8
        lo, hi = pairs[i]
        ebit = (hi & 0x40000000) != 0
        if i in entries:
            lines.append(f"L0_{pc:04X}:")
        for st in _emit_pair_body(hi, lo, False, vi_type="uint16_t"):
            lines.append(f"    {st}")
        if ebit:
            if i + 1 < pair_count:
                d_lo, d_hi = pairs[i + 1]
                for st in _emit_pair_body(d_hi, d_lo, False, vi_type="uint16_t"):
                    lines.append(f"    {st}")
            lines.append(f"    endPc = 0x{((pc + 16) & 0xFF8):04X}u; goto vu0_exit;")
            skip_next = True

    lines.extend([
        "vu0_exit:",
        "    vf[0] = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);",
        "    vi[0] = 0;",
        "    ctx->vu0_pc = endPc;",
        "    ctx->vu0_tpc = endPc;",
        "    ctx->vu0_vpu_stat &= 0xFF00u;",
        "    ctx->vu0_vpu_stat2 = 0u;",
        "    return true;",
        "}",
        "",
    ])
    return "\n".join(lines), code_hash, code_size


def emit_vu1_aot_cpp(elf_path: Path, out_cpp: Path) -> Dict[str, object]:
    """Lift all CITH VU0 & VU1 microprograms from an ELF's .sndata into a native C++ TU."""
    info = ps2_snr1.parse_elf_snr1(elf_path)
    elf_bytes = elf_path.read_bytes()
    exps = {s.name: s.va for s in info.exports}
    vu1prog_vas = {s.va for s in info.exports if s.name.startswith("VU1PROG_")}
    vu0prog_vas = {s.va for s in info.exports if s.name.startswith("VU0PROG_")}

    def read_va(va: int, size: int) -> bytes:
        for sec in info.sections.values():
            if sec.addr <= va < sec.addr + sec.size:
                off = sec.offset + (va - sec.addr)
                return elf_bytes[off:off + size]
        return b""

    header = """/* Auto-generated by cith-recomp/targets/ps2_vu1_aot.py from ELF .sndata VU0/VU1 microprograms. */
#include "ps2_runtime.h"
#include "runtime/ps2_vu1.h"
#include "runtime/ps2_pipeline.h"
#include "ps2/cith_ps2_gl_gs.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#if defined(USE_SSE2NEON)
#include "sse2neon.h"
#else
#include <immintrin.h>
#endif
#include <limits>
#include <map>
#include <mutex>
#include <utility>

namespace {

static inline float vuBitsToFloat(uint32_t bits) {
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

template <int Lane>
static inline __m128 vuBc(__m128 v) {
    return _mm_shuffle_ps(v, v, _MM_SHUFFLE(Lane, Lane, Lane, Lane));
}

template <int Lane>
static inline float vuLane(__m128 v) {
    return _mm_cvtss_f32(vuBc<Lane>(v));
}

static inline void vuAotStoreVf(__m128 &dst, __m128 val, uint8_t dest) {
    if (dest == 0xFu) { dst = val; return; }
    if (dest == 0u) return;
    alignas(16) static constexpr uint32_t kMasks[16][4] = {
        {0u,0u,0u,0u}, {0u,0u,0u,~0u}, {0u,0u,~0u,0u}, {0u,0u,~0u,~0u},
        {0u,~0u,0u,0u}, {0u,~0u,0u,~0u}, {0u,~0u,~0u,0u}, {0u,~0u,~0u,~0u},
        {~0u,0u,0u,0u}, {~0u,0u,0u,~0u}, {~0u,0u,~0u,0u}, {~0u,0u,~0u,~0u},
        {~0u,~0u,0u,0u}, {~0u,~0u,0u,~0u}, {~0u,~0u,~0u,0u}, {~0u,~0u,~0u,~0u},
    };
    dst = _mm_blendv_ps(dst, val, _mm_load_ps(reinterpret_cast<const float*>(kMasks[dest & 0xFu])));
}

struct VuFlagQueue {
    uint64_t rdy[8];
    uint32_t val[8];
    uint32_t count = 0u;
};

static inline void vuPushFlag(VuFlagQueue &q, uint64_t readyCyc, uint32_t value) {
    if (q.count < 8u) {
        q.rdy[q.count] = readyCyc;
        q.val[q.count] = value;
        ++q.count;
    } else {
        q.rdy[7] = readyCyc;
        q.val[7] = value;
    }
}

static inline void vuPushFlagFcset(VuFlagQueue &q, uint64_t issueCyc, uint64_t readyCyc, uint32_t value) {
    if (q.count > 0u && q.rdy[q.count - 1u] == issueCyc + 4u) {
        q.val[q.count - 1u] = value;
        return;
    }
    vuPushFlag(q, readyCyc, value);
}

static inline void vuCommitFlag(uint32_t &dst, VuFlagQueue &q, uint64_t cyc) {
    if (q.count == 0u) return;
    uint32_t k = 0u;
    while (k < q.count && q.rdy[k] <= cyc) {
        dst = q.val[k];
        ++k;
    }
    if (k > 0u) {
        const uint32_t rem = q.count - k;
        for (uint32_t i = 0u; i < rem; ++i) {
            q.rdy[i] = q.rdy[i + k];
            q.val[i] = q.val[i + k];
        }
        q.count = rem;
    }
}

static inline void vuFlushFlag(uint32_t &dst, VuFlagQueue &q) {
    if (q.count > 0u) {
        dst = q.val[q.count - 1u];
        q.count = 0u;
    }
}

struct VuPQueue {
    uint64_t rdy[2]{0u, 0u};
    float val[2]{0.0f, 0.0f};
    uint32_t count = 0u;
    uint64_t res_rdy = 0u;
};

static inline void vuCommitP(float &p, VuPQueue &pq, uint64_t cyc) {
    uint32_t k = 0u;
    while (k < pq.count && pq.rdy[k] <= cyc) {
        p = pq.val[k];
        ++k;
    }
    if (k > 0u) {
        const uint32_t rem = pq.count - k;
        for (uint32_t i = 0u; i < rem; ++i) {
            pq.rdy[i] = pq.rdy[i + k];
            pq.val[i] = pq.val[i + k];
        }
        pq.count = rem;
    }
}

static inline void vuWaitEfuRes(float &p, VuPQueue &pq, uint64_t &cyc) {
    if (cyc < pq.res_rdy) cyc = pq.res_rdy;
    vuCommitP(p, pq, cyc);
}

static inline void vuPushP(VuPQueue &pq, uint64_t cyc, uint32_t lat, float v) {
    if (pq.count < 2u) {
        pq.rdy[pq.count] = cyc + lat;
        pq.val[pq.count] = v;
        ++pq.count;
    } else {
        pq.rdy[1] = cyc + lat;
        pq.val[1] = v;
    }
    pq.res_rdy = cyc + (lat > 0u ? lat - 1u : 0u);
}

static inline void vuWaitP(float &p, VuPQueue &pq, uint64_t &cyc) {
    if (pq.count > 0u) {
        const uint64_t lastRdy = pq.rdy[pq.count - 1u];
        if (cyc < lastRdy) cyc = lastRdy;
        p = pq.val[pq.count - 1u];
        pq.count = 0u;
    }
}

static inline void vuFlushP(float &p, VuPQueue &pq) {
    if (pq.count > 0u) {
        p = pq.val[pq.count - 1u];
        pq.count = 0u;
    }
}

static inline uint32_t vuAotCalcMac(__m128 val, uint8_t dest) {
    alignas(16) uint32_t b[4];
    _mm_store_ps(reinterpret_cast<float*>(b), val);
    uint32_t m = 0u;
    if ((dest & 8u) != 0u) { if ((b[0] & 0x7F800000u) == 0u) m |= 0x08u; if (b[0] & 0x80000000u) m |= 0x80u; }
    if ((dest & 4u) != 0u) { if ((b[1] & 0x7F800000u) == 0u) m |= 0x04u; if (b[1] & 0x80000000u) m |= 0x40u; }
    if ((dest & 2u) != 0u) { if ((b[2] & 0x7F800000u) == 0u) m |= 0x02u; if (b[2] & 0x80000000u) m |= 0x20u; }
    if ((dest & 1u) != 0u) { if ((b[3] & 0x7F800000u) == 0u) m |= 0x01u; if (b[3] & 0x80000000u) m |= 0x10u; }
    return m;
}

static inline void vuAotQueueMacOnly(__m128 val, uint8_t dest, uint64_t readyCyc, VuFlagQueue &mac_q) {
    vuPushFlag(mac_q, readyCyc, vuAotCalcMac(val, dest));
}

static inline void vuAotStoreVfQueueMac(__m128 &dst, __m128 val, uint8_t dest, uint64_t readyCyc, VuFlagQueue &mac_q) {
    vuPushFlag(mac_q, readyCyc, vuAotCalcMac(val, dest));
    vuAotStoreVf(dst, val, dest);
}

static inline void vuAotStoreMem(uint8_t *dst, __m128 val, uint8_t dest) {
    if (dest == 0xFu) {
        _mm_storeu_ps(reinterpret_cast<float*>(dst), val);
        return;
    }
    __m128 cur = _mm_loadu_ps(reinterpret_cast<const float*>(dst));
    vuAotStoreVf(cur, val, dest);
    _mm_storeu_ps(reinterpret_cast<float*>(dst), cur);
}

static inline int32_t vuAotLoadI16(const uint8_t *src) {
    uint16_t v;
    std::memcpy(&v, src, 2);
    return static_cast<int32_t>(static_cast<int16_t>(v));
}

static inline void vuAotStoreI16(uint8_t *dst, uint16_t val, uint8_t dest) {
    const uint32_t w = static_cast<uint32_t>(val);
    if (dest & 8u) std::memcpy(dst + 0, &w, 4);
    if (dest & 4u) std::memcpy(dst + 4, &w, 4);
    if (dest & 2u) std::memcpy(dst + 8, &w, 4);
    if (dest & 1u) std::memcpy(dst + 12, &w, 4);
}

template <int Comp>
static inline int32_t vuAotMtir(__m128 v) {
    const uint32_t w = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_castps_si128(vuBc<Comp>(v))));
    return static_cast<int32_t>(static_cast<int16_t>(w & 0xFFFFu));
}

static inline __m128 vuAotMfir(int32_t v) {
    const int32_t s16 = static_cast<int32_t>(static_cast<int16_t>(v & 0xFFFF));
    return _mm_castsi128_ps(_mm_set1_epi32(s16));
}

static inline float vuAotDiv(float num, float den) {
    if (den == 0.0f)
        return std::copysign(std::numeric_limits<float>::max(), num * den);
    return num / den;
}

static inline uint32_t vuAotClip(__m128 vs, __m128 vt, uint32_t clip) {
    alignas(16) float a[4], b[4];
    _mm_store_ps(a, vs);
    _mm_store_ps(b, vt);
    const float w = std::fabs(b[3]);
    uint32_t f = 0u;
    if (a[0] >  w) f |= 0x01u;
    if (a[0] < -w) f |= 0x02u;
    if (a[1] >  w) f |= 0x04u;
    if (a[1] < -w) f |= 0x08u;
    if (a[2] >  w) f |= 0x10u;
    if (a[2] < -w) f |= 0x20u;
    return ((clip << 6) | f) & 0xFFFFFFu;
}

static inline void vuAotOpmula(__m128 &acc, __m128 vs, __m128 vt) {
    alignas(16) float a[4], b[4], c[4];
    _mm_store_ps(a, vs); _mm_store_ps(b, vt); _mm_store_ps(c, acc);
    c[0] = a[1] * b[2]; c[1] = a[2] * b[0]; c[2] = a[0] * b[1];
    acc = _mm_load_ps(c);
}

static inline void vuAotOpmulaQueueMac(__m128 &acc, __m128 vs, __m128 vt, uint64_t readyCyc, VuFlagQueue &mac_q) {
    vuAotOpmula(acc, vs, vt);
    vuPushFlag(mac_q, readyCyc, vuAotCalcMac(acc, 0xEu));
}

static inline void vuAotOpmsub(__m128 &vd, __m128 acc, __m128 vs, __m128 vt) {
    alignas(16) float a[4], b[4], c[4], d[4];
    _mm_store_ps(a, vs); _mm_store_ps(b, vt); _mm_store_ps(c, acc); _mm_store_ps(d, vd);
    d[0] = c[0] - a[1] * b[2]; d[1] = c[1] - a[2] * b[0]; d[2] = c[2] - a[0] * b[1];
    vd = _mm_load_ps(d);
}

static inline void vuAotOpmsubMacOnly(__m128 acc, __m128 vs, __m128 vt, uint64_t readyCyc, VuFlagQueue &mac_q) {
    alignas(16) float a[4], b[4], c[4];
    _mm_store_ps(a, vs); _mm_store_ps(b, vt); _mm_store_ps(c, acc);
    __m128 r = _mm_set_ps(0.0f, c[2] - a[0] * b[1], c[1] - a[2] * b[0], c[0] - a[1] * b[2]);
    vuPushFlag(mac_q, readyCyc, vuAotCalcMac(r, 0xEu));
}

static inline void vuAotOpmsubQueueMac(__m128 &vd, __m128 acc, __m128 vs, __m128 vt, uint64_t readyCyc, VuFlagQueue &mac_q) {
    vuAotOpmsub(vd, acc, vs, vt);
    vuPushFlag(mac_q, readyCyc, vuAotCalcMac(vd, 0xEu));
}

static inline float vuAotEsin(float value) {
    constexpr float k[5] = {1.0f, -0.166666567325592f, 0.008333025500178f, -0.000198074136279f, 0.000002601886990f};
    const float s2 = value * value;
    float p = k[4];
    p = k[3] + s2 * p; p = k[2] + s2 * p; p = k[1] + s2 * p; p = k[0] + s2 * p;
    return value * p;
}

static uint64_t vuAotFnv1a(const uint8_t *data, uint32_t len) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint32_t i = 0; i < len; ++i) {
        h ^= data[i];
        h *= 0x100000001B3ull;
    }
    return h;
}

"""

    funcs_cpp: List[str] = [header]
    vu0_entries: List[Tuple[str, int, int]] = []
    for name, s0, s1 in VU0_PROGRAM_SPECS:
        if s0 not in exps or s1 not in exps or exps[s1] <= exps[s0]:
            continue
        raw = read_va(exps[s0], exps[s1] - exps[s0])
        img, img_len = _extract_vu1_image(raw)
        if img_len == 0:
            continue
        try:
            res = _generate_vu0_program_cpp(name, img, extra_entry_pcs=vu0prog_vas)
        except ValueError as exc:
            print(f"[vu1-aot] warning: skipping VU0 program {name} (interpreter fallback): {exc}", file=sys.stderr)
            continue
        if res is not None:
            fn_cpp, code_hash, code_size = res
            funcs_cpp.append(fn_cpp)
            vu0_entries.append((name, code_hash, code_size))

    entries: List[Tuple[str, int, int]] = []
    for name, s0, s1 in VU1_PROGRAM_SPECS:
        if s0 not in exps or s1 not in exps or exps[s1] <= exps[s0]:
            continue
        raw = read_va(exps[s0], exps[s1] - exps[s0])
        img, img_len = _extract_vu1_image(raw)
        if img_len == 0:
            continue
        try:
            fn_cpp, code_hash, code_size = _generate_program_cpp(name, img, extra_entry_pcs=vu1prog_vas)
        except ValueError as exc:
            print(f"[vu1-aot] warning: skipping VU1 program {name} (interpreter fallback): {exc}", file=sys.stderr)
            continue
        funcs_cpp.append(fn_cpp)
        entries.append((name, code_hash, code_size))

    funcs_cpp.append("""
struct Vu0AotEntry {
    const char *name;
    uint64_t hash;
    uint32_t len;
    bool (*fn)(R5900Context *, uint32_t);
};

static const Vu0AotEntry kVu0AotEntries[] = {
""")
    for name, code_hash, code_size in vu0_entries:
        funcs_cpp.append(f'    {{"{name}", 0x{code_hash:016X}ull, {code_size}u, vu0_aot_{name}}},')
    funcs_cpp.append("""};

struct VuAotEntry {
    const char *name;
    uint64_t hash;
    uint32_t len;
    void (*fn)(VU1State &, uint8_t *, uint32_t, uint32_t, void (*)(void *, uint32_t), void *, bool *);
};

static const VuAotEntry kVuAotEntries[] = {
""")
    for name, code_hash, code_size in entries:
        funcs_cpp.append(f'    {{"{name}", 0x{code_hash:016X}ull, {code_size}u, vu1_aot_{name}}},')
    funcs_cpp.append("""};

struct VuAotNativeHook {
    const char *progName;
    uint32_t pc;
    uint8_t kind; // 1=objRender, 2=lvlIntPos, 3=lvlIntPos2nd, 4=lvlFloatPos, 5=lvlFloatPos2nd,
                  // 6=objFullClip, 11=objNoTex
};

static const VuAotNativeHook kVuAotNativeHooks[] = {
""")
    hook_specs = [
        ("object", "VU1PROG_OBJECT_Render", 1),
        ("object", "VU1PROG_OBJECT_RenderClip", 1),
        ("object", "VU1PROG_OBJECT_RenderFullClip", 6),
        ("object", "VU1PROG_OBJECT_RenderNoTexture", 11),
        ("level", "VU1PROG_LEVEL_Render", 2),
        ("level", "VU1PROG_LEVEL_RenderClip", 2),
        ("level", "VU1PROG_LEVEL_Render_2ndPass", 3),
        ("level", "VU1PROG_LEVEL_RenderClip_2ndPass", 3),
        ("level", "VU1PROG_LEVEL_Render_UVComp", 4),
        ("level", "VU1PROG_LEVEL_RenderClip_UVComp", 4),
        ("level", "VU1PROG_LEVEL_Render_UVComp_2ndPass", 5),
        ("level", "VU1PROG_LEVEL_RenderClip_UVComp_2ndPass", 5),
    ]
    for prog_name, sym_name, kind_id in hook_specs:
        va = exps.get(sym_name)
        if va is not None:
            funcs_cpp.append(f'    {{"{prog_name}", 0x{va & 0x3FF8:04X}u, {kind_id}u}},')
    funcs_cpp.append("""};

static uint8_t findNativeHookKind(const char *progName, uint32_t startPC) {
    const uint32_t pc = startPC & 0x3FF8u;
    for (const auto &h : kVuAotNativeHooks) {
        if (h.pc == pc && std::strcmp(h.progName, progName) == 0)
            return h.kind;
    }
    return 0u;
}

static bool tryNativeVu1Draw(VU1State &s, uint8_t *vuData, uint32_t dataSize, uint8_t kind) {
    static const uint32_t s_kindMask = []() -> uint32_t {
        if (const char *env = std::getenv("CITH_PS2_NATIVE_VU1_MASK"))
            return static_cast<uint32_t>(std::strtoul(env, nullptr, 0));
        return 0x87Eu; // kinds 1..6 + 11 enabled
    }();
    if (((s_kindMask >> kind) & 1u) == 0u)
        return false;
    if (!vuData || dataSize < 16u || (dataSize & (dataSize - 1u)) != 0u)
        return false;
    const uint32_t dataMask = dataSize - 1u;
    const uint32_t top = s.top & 0x3FFu;
    auto qwAt = [vuData, dataMask, top](uint32_t off) -> const uint8_t * {
        return vuData + (((top + off) * 16u) & dataMask);
    };

    uint64_t tagLo = 0u, tagHi = 0u;
    std::memcpy(&tagLo, qwAt(0u), 8u);
    std::memcpy(&tagHi, qwAt(0u) + 8u, 8u);
    const uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFFu);
    const uint32_t flg = static_cast<uint32_t>((tagLo >> 58) & 0x3u);
    const uint32_t nreg = static_cast<uint32_t>((tagLo >> 60) & 0xFu);
    const uint8_t pre = static_cast<uint8_t>((tagLo >> 46) & 1u);
    const uint32_t primReg = static_cast<uint32_t>((tagLo >> 47) & 0x7FFu);
    bool isXyzf2 = false;
    if (kind == 11u) {
        if (nloop == 0u || nloop > 84u || flg != 0u || nreg != 2u)
            return false;
        const uint32_t r0 = static_cast<uint32_t>(tagHi & 0xFu);
        const uint32_t r1 = static_cast<uint32_t>((tagHi >> 4) & 0xFu);
        if (r0 != 0x1u || (r1 != 0x4u && r1 != 0x5u))
            return false;
        isXyzf2 = (r1 == 0x4u);
    } else if (kind == 6u) {
        if (nloop == 0u || nloop > 57u || flg != 0u || nreg != 3u)
            return false;
        const uint32_t r0 = static_cast<uint32_t>(tagHi & 0xFu);
        const uint32_t r1 = static_cast<uint32_t>((tagHi >> 4) & 0xFu);
        const uint32_t r2 = static_cast<uint32_t>((tagHi >> 8) & 0xFu);
        if (r0 != 0x2u || r1 != 0x1u || (r2 != 0x4u && r2 != 0x5u))
            return false;
        isXyzf2 = (r2 == 0x4u);
    } else {
        if (nloop == 0u || nloop > 84u || flg != 0u || nreg != 3u)
            return false;
        const uint32_t r0 = static_cast<uint32_t>(tagHi & 0xFu);
        const uint32_t r1 = static_cast<uint32_t>((tagHi >> 4) & 0xFu);
        const uint32_t r2 = static_cast<uint32_t>((tagHi >> 8) & 0xFu);
        if (r0 != 0x2u || r1 != 0x1u || (r2 != 0x4u && r2 != 0x5u))
            return false;
        isXyzf2 = (r2 == 0x4u);
    }
    if (pre != 0u) {
        const uint32_t pt = primReg & 0x7u;
        if (pt != 3u && pt != 4u)
            return false;
    }

    float scroll[2]{};
    if (kind != 11u)
        std::memcpy(scroll, qwAt(1u), 8u);
    float accU = s.vf[13][0];
    float accV = s.vf[13][1];
    if (kind == 2u || kind == 4u) {
        float uvBase[2]{};
        std::memcpy(uvBase, qwAt(2u), 8u);
        accU = uvBase[0];
        accV = uvBase[1];
    }

    std::vector<uint8_t> buf = ps2_pipeline::takeBuffer();
    const size_t totalBytes = sizeof(CithPs2NativeVu1Header) + static_cast<size_t>(nloop) * sizeof(CithPs2NativeVu1Vert);
    buf.resize(totalBytes);

    CithPs2NativeVu1Header hdr{};
    std::memcpy(hdr.mat + 0, s.vf[1], 16u);
    std::memcpy(hdr.mat + 4, s.vf[2], 16u);
    std::memcpy(hdr.mat + 8, s.vf[3], 16u);
    std::memcpy(hdr.mat + 12, s.vf[4], 16u);
    hdr.primReg = primReg;
    hdr.hasPre = pre;
    const bool is2ndPass = (kind == 3u || kind == 5u);
    hdr.flags = (is2ndPass ? 1u : 0u) | (isXyzf2 ? 2u : 0u);
    hdr.vertCount = static_cast<uint16_t>(nloop);
    std::memcpy(buf.data(), &hdr, sizeof(hdr));

    CithPs2NativeVu1Vert *dst = reinterpret_cast<CithPs2NativeVu1Vert *>(buf.data() + sizeof(hdr));
    constexpr float kUvScale = 0.000244140625f; // 1 / 4096

    if (kind == 1u) {
        for (uint32_t i = 0u; i < nloop; ++i) {
            float pos[3];
            uint32_t rgba[4];
            float uv[2];
            std::memcpy(pos, qwAt(4u + i), 12u);
            std::memcpy(rgba, qwAt(88u + i), 16u);
            std::memcpy(uv, qwAt(172u + i), 8u);
            dst[i].px = pos[0];
            dst[i].py = pos[1];
            dst[i].pz = pos[2];
            dst[i].u = uv[0] + scroll[0];
            dst[i].v = uv[1] + scroll[1];
            dst[i].r = static_cast<uint8_t>(rgba[0] & 0xFFu);
            dst[i].g = static_cast<uint8_t>(rgba[1] & 0xFFu);
            dst[i].b = static_cast<uint8_t>(rgba[2] & 0xFFu);
            dst[i].a = static_cast<uint8_t>(rgba[3] & 0xFFu);
        }
    } else if (kind == 2u || kind == 3u) {
        for (uint32_t i = 0u; i < nloop; ++i) {
            int32_t posI[3];
            uint32_t rgba[4];
            int32_t uvD[2];
            std::memcpy(posI, qwAt(4u + i), 12u);
            std::memcpy(rgba, qwAt(88u + i), 16u);
            std::memcpy(uvD, qwAt(172u + i), 8u);
            accU += static_cast<float>(uvD[0]) * kUvScale;
            accV += static_cast<float>(uvD[1]) * kUvScale;
            dst[i].px = static_cast<float>(posI[0]);
            dst[i].py = static_cast<float>(posI[1]);
            dst[i].pz = static_cast<float>(posI[2]);
            dst[i].u = accU + scroll[0];
            dst[i].v = accV + scroll[1];
            dst[i].r = static_cast<uint8_t>(rgba[0] & 0xFFu);
            dst[i].g = static_cast<uint8_t>(rgba[1] & 0xFFu);
            dst[i].b = static_cast<uint8_t>(rgba[2] & 0xFFu);
            dst[i].a = static_cast<uint8_t>(rgba[3] & 0xFFu);
        }
        s.vf[13][0] = accU;
        s.vf[13][1] = accV;
    } else if (kind == 4u || kind == 5u) {
        for (uint32_t i = 0u; i < nloop; ++i) {
            float pos[3];
            uint32_t rgba[4];
            int32_t uvD[2];
            std::memcpy(pos, qwAt(4u + i), 12u);
            std::memcpy(rgba, qwAt(88u + i), 16u);
            std::memcpy(uvD, qwAt(172u + i), 8u);
            accU += static_cast<float>(uvD[0]) * kUvScale;
            accV += static_cast<float>(uvD[1]) * kUvScale;
            dst[i].px = pos[0];
            dst[i].py = pos[1];
            dst[i].pz = pos[2];
            dst[i].u = accU + scroll[0];
            dst[i].v = accV + scroll[1];
            dst[i].r = static_cast<uint8_t>(rgba[0] & 0xFFu);
            dst[i].g = static_cast<uint8_t>(rgba[1] & 0xFFu);
            dst[i].b = static_cast<uint8_t>(rgba[2] & 0xFFu);
            dst[i].a = static_cast<uint8_t>(rgba[3] & 0xFFu);
        }
        s.vf[13][0] = accU;
        s.vf[13][1] = accV;
    } else if (kind == 6u) {
        for (uint32_t i = 0u; i < nloop; ++i) {
            const uint32_t base = 4u + 3u * i;
            float uv[2];
            uint32_t rgba[4];
            float pos[3];
            std::memcpy(uv, qwAt(base + 0u), 8u);
            std::memcpy(rgba, qwAt(base + 1u), 16u);
            std::memcpy(pos, qwAt(base + 2u), 12u);
            dst[i].px = pos[0];
            dst[i].py = pos[1];
            dst[i].pz = pos[2];
            dst[i].u = uv[0] + scroll[0];
            dst[i].v = uv[1] + scroll[1];
            dst[i].r = static_cast<uint8_t>(rgba[0] & 0xFFu);
            dst[i].g = static_cast<uint8_t>(rgba[1] & 0xFFu);
            dst[i].b = static_cast<uint8_t>(rgba[2] & 0xFFu);
            dst[i].a = static_cast<uint8_t>(rgba[3] & 0xFFu);
        }
    } else { // kind == 11u: OBJECT_RenderNoTexture
        uint32_t rgba[4];
        std::memcpy(rgba, qwAt(88u), 16u);
        const uint8_t cr = static_cast<uint8_t>(rgba[0] & 0xFFu);
        const uint8_t cg = static_cast<uint8_t>(rgba[1] & 0xFFu);
        const uint8_t cb = static_cast<uint8_t>(rgba[2] & 0xFFu);
        const uint8_t ca = static_cast<uint8_t>(rgba[3] & 0xFFu);
        for (uint32_t i = 0u; i < nloop; ++i) {
            float pos[3];
            std::memcpy(pos, qwAt(4u + i), 12u);
            dst[i].px = pos[0];
            dst[i].py = pos[1];
            dst[i].pz = pos[2];
            dst[i].u = 0.0f;
            dst[i].v = 0.0f;
            dst[i].r = cr;
            dst[i].g = cg;
            dst[i].b = cb;
            dst[i].a = ca;
        }
    }

    cithGlGsSubmitNativeVu1(std::move(buf));
    return true;
}

static bool dispatchVu0Aot(R5900Context *ctx, const uint8_t *vu0Code, uint32_t codeSize, uint64_t codeGen, uint32_t startPC) {
    static thread_local uint64_t s_cachedGen = UINT64_MAX;
    static thread_local const Vu0AotEntry *s_cachedEntry = nullptr;
    if (s_cachedGen != codeGen) {
        s_cachedGen = codeGen;
        s_cachedEntry = nullptr;
        for (const auto &e : kVu0AotEntries) {
            if (e.len <= codeSize && vuAotFnv1a(vu0Code, e.len) == e.hash) {
                s_cachedEntry = &e;
                break;
            }
        }
    }
    if (!s_cachedEntry)
        return false;
    return s_cachedEntry->fn(ctx, startPC);
}

// CITH_PS2_VU_STATS=1: every 5 s, how many VU1 runs went native and which ones fell back to the
// interpreter (unknown code image by its leading-bytes hash, or a start address the program has no entry for).
struct VuAotStats {
    bool enabled = std::getenv("CITH_PS2_VU_STATS") != nullptr;
    std::mutex mutex;
    std::map<const char *, uint64_t> native;
    std::map<std::pair<uint64_t, uint32_t>, uint64_t> unknownCode;
    std::map<std::pair<const char *, uint32_t>, uint64_t> unknownEntry;
    std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();

    void report() {
        const auto now = std::chrono::steady_clock::now();
        if (now - last < std::chrono::seconds(5))
            return;
        last = now;
        std::fprintf(stderr, "[vu-stats] native:");
        for (const auto &kv : native)
            std::fprintf(stderr, " %s=%llu", kv.first, static_cast<unsigned long long>(kv.second));
        for (const auto &kv : unknownCode)
            std::fprintf(stderr, " | interp unknown-code head=%016llx pc=%04x n=%llu",
                         static_cast<unsigned long long>(kv.first.first), kv.first.second,
                         static_cast<unsigned long long>(kv.second));
        for (const auto &kv : unknownEntry)
            std::fprintf(stderr, " | interp %s entry pc=%04x n=%llu", kv.first.first, kv.first.second,
                         static_cast<unsigned long long>(kv.second));
        std::fprintf(stderr, "\\n");
        native.clear();
        unknownCode.clear();
        unknownEntry.clear();
    }
};

static VuAotStats &vuAotStats() {
    static VuAotStats stats;
    return stats;
}

#if !defined(USE_SSE2NEON)
struct VuAotKickFp {
    void (*fn)(void *, uint32_t);
    void *ctx;
    unsigned int csr;
};

static void vuAotKickCallerFp(void *p, uint32_t qaddr) {
    const VuAotKickFp &k = *static_cast<const VuAotKickFp *>(p);
    const unsigned int vuCsr = _mm_getcsr();
    _mm_setcsr(k.csr);
    k.fn(k.ctx, qaddr);
    _mm_setcsr(vuCsr);
}
#endif

static bool dispatchVu1Aot(VU1State &s, const uint8_t *vuCode, uint32_t codeSize, uint64_t codeGen,
                           uint8_t *vuData, uint32_t dataSize, uint32_t startPC,
                           void (*xgkick)(void *, uint32_t), void *xgCtx) {
    static thread_local uint64_t s_cachedGen = UINT64_MAX;
    static thread_local const VuAotEntry *s_cachedEntry = nullptr;
    if (s_cachedGen != codeGen) {
        s_cachedGen = codeGen;
        s_cachedEntry = nullptr;
        for (const auto &e : kVuAotEntries) {
            if (e.len <= codeSize && vuAotFnv1a(vuCode, e.len) == e.hash) {
                s_cachedEntry = &e;
                break;
            }
        }
    }
    bool handled = false;
    if (s_cachedEntry && cithGlGsNativeVu1Enabled()) {
        const uint8_t hookKind = findNativeHookKind(s_cachedEntry->name, startPC);
        if (hookKind != 0u && tryNativeVu1Draw(s, vuData, dataSize, hookKind)) {
            handled = true;
            VuAotStats &stats = vuAotStats();
            if (stats.enabled) {
                std::lock_guard<std::mutex> lock(stats.mutex);
                ++stats.native[s_cachedEntry->name];
                stats.report();
            }
            return true;
        }
    }
    if (s_cachedEntry) {
#if !defined(USE_SSE2NEON)
        // The VU treats denormal operands and results as zero. Running the lifted code with DAZ|FTZ
        // matches that and avoids the x86 microcode assist per denormal operand (on Nehalem ~150 cycles,
        // which made VU1 5x slower there). XGKICK leaves the VU: the GS/renderer run with the caller's MXCSR.
        static const bool s_keepDenormals = std::getenv("CITH_PS2_VU1_DENORMALS") != nullptr;
        if (!s_keepDenormals) {
            VuAotKickFp kick{xgkick, xgCtx, _mm_getcsr()};
            _mm_setcsr(kick.csr | 0x8040u);
            s_cachedEntry->fn(s, vuData, dataSize, startPC, &vuAotKickCallerFp, &kick, &handled);
            _mm_setcsr(kick.csr);
        } else
#endif
            s_cachedEntry->fn(s, vuData, dataSize, startPC, xgkick, xgCtx, &handled);
    }
    VuAotStats &stats = vuAotStats();
    if (stats.enabled) {
        std::lock_guard<std::mutex> lock(stats.mutex);
        if (!s_cachedEntry)
            ++stats.unknownCode[{vuAotFnv1a(vuCode, codeSize < 256u ? codeSize : 256u), startPC}];
        else if (!handled)
            ++stats.unknownEntry[{s_cachedEntry->name, startPC}];
        else
            ++stats.native[s_cachedEntry->name];
        stats.report();
    }
    return handled;
}

} // namespace

extern void ps2_set_vu0_aot_callback(bool (*cb)(R5900Context *, const uint8_t *, uint32_t, uint64_t, uint32_t));
extern void ps2_set_vu1_aot_callback(bool (*cb)(VU1State &, const uint8_t *, uint32_t, uint64_t, uint8_t *, uint32_t, uint32_t, void (*)(void *, uint32_t), void *));

void cith_register_vu1_aot() {
    ps2_set_vu0_aot_callback(&dispatchVu0Aot);
    ps2_set_vu1_aot_callback(&dispatchVu1Aot);
}
""")

    out_cpp.parent.mkdir(parents=True, exist_ok=True)
    out_cpp.write_text("\n".join(funcs_cpp), encoding="utf-8")
    return {
        "out_cpp": str(out_cpp),
        "vu0_programs": [{"name": n, "hash": f"0x{h:016X}", "bytes": sz} for n, h, sz in vu0_entries],
        "programs": [{"name": n, "hash": f"0x{h:016X}", "bytes": sz} for n, h, sz in entries],
    }
