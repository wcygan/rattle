#!/usr/bin/env python3
"""
Apple Silicon AArch64 Hardware Differential Oracle.

Three-way verification against:
  1. rattle/compiler/backend/arm64/src/encode.rt  (Rattle compiler encoder)
  2. arm64-model/Arm64/{Isa,Semantics}.lean       (Lean 4 formal ISA & semantics)
  3. Real Apple Silicon hardware via ./jit_runner (MAP_JIT execution)

Checks EVERY architectural GPR (x0..x17, x19..x28, x30), NZCV flags, 256-byte
scratch memory, x18 preservation, and 16-byte SP alignment/preservation.
"""

from __future__ import annotations

import os
import random
import re
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, List, Optional, Tuple

MASK64 = (1 << 64) - 1
MASK32 = (1 << 32) - 1
SCRATCH_SIZE = 256

# Architectural GPRs testable via jit_runner (excludes x18 Darwin platform reg
# and x29 trampoline frame pointer; x30 is LR, 31 is SP/XZR by context).
TEST_GPRS = [r for r in range(29) if r != 18]
ALL_VALID_REGS = [r for r in range(32) if r != 18]

COND_NAMES = {
    0x0: "EQ", 0x1: "NE", 0x2: "CS", 0x3: "CC",
    0x4: "MI", 0x5: "PL", 0x6: "VS", 0x7: "VC",
    0x8: "HI", 0x9: "LS", 0xA: "GE", 0xB: "LT",
    0xC: "GT", 0xD: "LE", 0xE: "AL",
}

EDGE_U64 = [
    0,
    1,
    2,
    (1 << 32) - 1,
    1 << 32,
    (1 << 63) - 1,
    1 << 63,
    (1 << 64) - 2,
    (1 << 64) - 1,
]

# ---------------------------------------------------------------------------
# Independent ARMv8-A Reference Encoder & Decoder
# ---------------------------------------------------------------------------


def _check_reg(r: int, *, allow_31: bool = True) -> int:
    if r == 18:
        raise ValueError("register x18 is reserved on Darwin AAPCS64")
    if r < 0 or r > (31 if allow_31 else 30):
        raise ValueError(f"invalid register index {r}")
    return r


def _check_hw(shift: int) -> int:
    if shift not in (0, 16, 32, 48):
        raise ValueError(f"invalid MOVZ/MOVK shift {shift}")
    return shift // 16


def _check_uoff(offset: int, scale: int) -> int:
    if offset < 0 or offset % scale != 0:
        raise ValueError(f"unaligned or negative offset {offset} for scale {scale}")
    imm12 = offset // scale
    if imm12 > 0xFFF:
        raise ValueError(f"offset {offset} out of 12-bit scaled range")
    return imm12


def _check_pair_imm7(offset: int) -> int:
    if offset % 8 != 0:
        raise ValueError(f"unaligned STP/LDP offset {offset}")
    imm = offset // 8
    if imm < -64 or imm > 63:
        raise ValueError(f"STP/LDP offset {offset} out of range (-512..=504)")
    return imm & 0x7F


def _sign_extend(val: int, bits: int) -> int:
    sign_bit = 1 << (bits - 1)
    val &= (1 << bits) - 1
    return (val - (1 << bits)) if (val & sign_bit) else val


def enc_movz(rd: int, imm16: int, shift: int = 0) -> int:
    _check_reg(rd)
    if not (0 <= imm16 <= 0xFFFF):
        raise ValueError(f"imm16 out of range: {imm16}")
    hw = _check_hw(shift)
    return 0xD2800000 | (hw << 21) | (imm16 << 5) | rd


def enc_movk(rd: int, imm16: int, shift: int = 0) -> int:
    _check_reg(rd)
    if not (0 <= imm16 <= 0xFFFF):
        raise ValueError(f"imm16 out of range: {imm16}")
    hw = _check_hw(shift)
    return 0xF2800000 | (hw << 21) | (imm16 << 5) | rd


def enc_add_imm(rd: int, rn: int, imm12: int, shift12: bool = False) -> int:
    _check_reg(rd)
    _check_reg(rn)
    if not (0 <= imm12 <= 0xFFF):
        raise ValueError(f"imm12 out of range: {imm12}")
    sh = 1 if shift12 else 0
    return 0x91000000 | (sh << 22) | (imm12 << 10) | (rn << 5) | rd


def enc_sub_imm(rd: int, rn: int, imm12: int, shift12: bool = False) -> int:
    _check_reg(rd)
    _check_reg(rn)
    if not (0 <= imm12 <= 0xFFF):
        raise ValueError(f"imm12 out of range: {imm12}")
    sh = 1 if shift12 else 0
    return 0xD1000000 | (sh << 22) | (imm12 << 10) | (rn << 5) | rd


def enc_subs_imm(rd: int, rn: int, imm12: int, shift12: bool = False) -> int:
    _check_reg(rd)
    _check_reg(rn)
    if not (0 <= imm12 <= 0xFFF):
        raise ValueError(f"imm12 out of range: {imm12}")
    sh = 1 if shift12 else 0
    return 0xF1000000 | (sh << 22) | (imm12 << 10) | (rn << 5) | rd


def enc_add_reg(rd: int, rn: int, rm: int) -> int:
    _check_reg(rd); _check_reg(rn); _check_reg(rm)
    return 0x8B000000 | (rm << 16) | (rn << 5) | rd


def enc_sub_reg(rd: int, rn: int, rm: int) -> int:
    _check_reg(rd); _check_reg(rn); _check_reg(rm)
    return 0xCB000000 | (rm << 16) | (rn << 5) | rd


def enc_subs_reg(rd: int, rn: int, rm: int) -> int:
    _check_reg(rd); _check_reg(rn); _check_reg(rm)
    return 0xEB000000 | (rm << 16) | (rn << 5) | rd


def enc_cmp_reg(rn: int, rm: int) -> int:
    return enc_subs_reg(31, rn, rm)


def enc_mul(rd: int, rn: int, rm: int) -> int:
    _check_reg(rd); _check_reg(rn); _check_reg(rm)
    return 0x9B007C00 | (rm << 16) | (rn << 5) | rd


def enc_and_reg(rd: int, rn: int, rm: int) -> int:
    _check_reg(rd); _check_reg(rn); _check_reg(rm)
    return 0x8A000000 | (rm << 16) | (rn << 5) | rd


def enc_orr_reg(rd: int, rn: int, rm: int) -> int:
    _check_reg(rd); _check_reg(rn); _check_reg(rm)
    return 0xAA000000 | (rm << 16) | (rn << 5) | rd


def enc_eor_reg(rd: int, rn: int, rm: int) -> int:
    _check_reg(rd); _check_reg(rn); _check_reg(rm)
    return 0xCA000000 | (rm << 16) | (rn << 5) | rd


def enc_lsl_reg(rd: int, rn: int, rm: int) -> int:
    _check_reg(rd); _check_reg(rn); _check_reg(rm)
    return 0x9AC02000 | (rm << 16) | (rn << 5) | rd


def enc_lsr_reg(rd: int, rn: int, rm: int) -> int:
    _check_reg(rd); _check_reg(rn); _check_reg(rm)
    return 0x9AC02400 | (rm << 16) | (rn << 5) | rd


def enc_udiv(rd: int, rn: int, rm: int) -> int:
    _check_reg(rd); _check_reg(rn); _check_reg(rm)
    return 0x9AC00800 | (rm << 16) | (rn << 5) | rd


def enc_ldr64(rt: int, rn: int, offset: int) -> int:
    _check_reg(rt); _check_reg(rn)
    imm12 = _check_uoff(offset, 8)
    return 0xF9400000 | (imm12 << 10) | (rn << 5) | rt


def enc_str64(rt: int, rn: int, offset: int) -> int:
    _check_reg(rt); _check_reg(rn)
    imm12 = _check_uoff(offset, 8)
    return 0xF9000000 | (imm12 << 10) | (rn << 5) | rt


def enc_str32(rt: int, rn: int, offset: int) -> int:
    _check_reg(rt); _check_reg(rn)
    imm12 = _check_uoff(offset, 4)
    return 0xB9000000 | (imm12 << 10) | (rn << 5) | rt


def enc_ldrb(rt: int, rn: int, offset: int) -> int:
    _check_reg(rt); _check_reg(rn)
    imm12 = _check_uoff(offset, 1)
    return 0x39400000 | (imm12 << 10) | (rn << 5) | rt


def enc_strb(rt: int, rn: int, offset: int) -> int:
    _check_reg(rt); _check_reg(rn)
    imm12 = _check_uoff(offset, 1)
    return 0x39000000 | (imm12 << 10) | (rn << 5) | rt


def enc_stp64_off(rt1: int, rt2: int, rn: int, offset: int) -> int:
    _check_reg(rt1); _check_reg(rt2); _check_reg(rn)
    imm7 = _check_pair_imm7(offset)
    return 0xA9000000 | (imm7 << 15) | (rt2 << 10) | (rn << 5) | rt1


def enc_ldp64_off(rt1: int, rt2: int, rn: int, offset: int) -> int:
    _check_reg(rt1); _check_reg(rt2); _check_reg(rn)
    imm7 = _check_pair_imm7(offset)
    return 0xA9400000 | (imm7 << 15) | (rt2 << 10) | (rn << 5) | rt1


def enc_stp64_pre(rt1: int, rt2: int, rn: int, offset: int) -> int:
    _check_reg(rt1); _check_reg(rt2); _check_reg(rn)
    imm7 = _check_pair_imm7(offset)
    return 0xA9800000 | (imm7 << 15) | (rt2 << 10) | (rn << 5) | rt1


def enc_ldp64_post(rt1: int, rt2: int, rn: int, offset: int) -> int:
    _check_reg(rt1); _check_reg(rt2); _check_reg(rn)
    imm7 = _check_pair_imm7(offset)
    return 0xA8C00000 | (imm7 << 15) | (rt2 << 10) | (rn << 5) | rt1


def enc_b(imm26: int) -> int:
    return 0x14000000 | (imm26 & 0x03FFFFFF)


def enc_bl(imm26: int) -> int:
    return 0x94000000 | (imm26 & 0x03FFFFFF)


def enc_b_cond(cond: int, imm19: int) -> int:
    if cond not in COND_NAMES:
        raise ValueError(f"invalid cond {cond}")
    return 0x54000000 | ((imm19 & 0x7FFFF) << 5) | cond


def enc_cbz(rt: int, imm19: int) -> int:
    _check_reg(rt)
    return 0xB4000000 | ((imm19 & 0x7FFFF) << 5) | rt


def enc_cbnz(rt: int, imm19: int) -> int:
    _check_reg(rt)
    return 0xB5000000 | ((imm19 & 0x7FFFF) << 5) | rt


def enc_ret(rn: int = 30) -> int:
    _check_reg(rn)
    return 0xD65F0000 | (rn << 5)


def enc_nop() -> int:
    return 0xD503201F


# ---------------------------------------------------------------------------
# Independent Machine-Word Decoder + Operational Semantics
# (Mirrors arm64-model/Arm64/Semantics.lean + extended Stage-0 core 25)
# ---------------------------------------------------------------------------


def eval_cond(cond: int, n: bool, z: bool, c: bool, v: bool) -> bool:
    if cond == 0x0: return z
    if cond == 0x1: return not z
    if cond == 0x2: return c
    if cond == 0x3: return not c
    if cond == 0x4: return n
    if cond == 0x5: return not n
    if cond == 0x6: return v
    if cond == 0x7: return not v
    if cond == 0x8: return c and (not z)
    if cond == 0x9: return not (c and (not z))
    if cond == 0xA: return n == v
    if cond == 0xB: return n != v
    if cond == 0xC: return (not z) and (n == v)
    if cond == 0xD: return not ((not z) and (n == v))
    return True  # AL (0xE) and NV (0xF)


def sub64_flags(a: int, b: int) -> Tuple[int, bool, bool, bool, bool]:
    a &= MASK64
    b &= MASK64
    res = (a - b) & MASK64
    n = bool((res >> 63) & 1)
    z = (res == 0)
    c = (a >= b)
    a_neg = bool((a >> 63) & 1)
    b_neg = bool((b >> 63) & 1)
    v = (a_neg != b_neg) and (n != a_neg)
    return res, n, z, c, v


@dataclass
class RefState:
    regs: List[int]        # x0..x30 (31 entries)
    sp: int
    pc: int
    flag_n: bool
    flag_z: bool
    flag_c: bool
    flag_v: bool
    scratch_base: int
    scratch: bytearray     # 256 bytes
    stack_mem: Dict[int, int]  # byte overlay for SP-relative stack ops

    def get_reg(self, r: int) -> int:
        return self.regs[r] if r < 31 else 0

    def set_reg(self, r: int, v: int) -> None:
        if r < 31:
            self.regs[r] = v & MASK64

    def get_reg_sp(self, r: int) -> int:
        return self.sp if r == 31 else self.get_reg(r)

    def set_reg_sp(self, r: int, v: int) -> None:
        if r == 31:
            self.sp = v & MASK64
        else:
            self.set_reg(r, v)

    @property
    def nzcv(self) -> int:
        return (
            (8 if self.flag_n else 0)
            | (4 if self.flag_z else 0)
            | (2 if self.flag_c else 0)
            | (1 if self.flag_v else 0)
        )

    def read_byte(self, addr: int) -> int:
        addr &= MASK64
        off = addr - self.scratch_base
        if 0 <= off < SCRATCH_SIZE:
            return self.scratch[off]
        if addr in self.stack_mem:
            return self.stack_mem[addr]
        raise RuntimeError(f"out-of-bounds memory read at 0x{addr:016x}")

    def write_byte(self, addr: int, val: int) -> None:
        addr &= MASK64
        val &= 0xFF
        off = addr - self.scratch_base
        if 0 <= off < SCRATCH_SIZE:
            self.scratch[off] = val
        else:
            self.stack_mem[addr] = val

    def read_u64(self, addr: int) -> int:
        v = 0
        for i in range(8):
            v |= self.read_byte(addr + i) << (8 * i)
        return v

    def write_u64(self, addr: int, val: int) -> None:
        for i in range(8):
            self.write_byte(addr + i, (val >> (8 * i)) & 0xFF)

    def write_u32(self, addr: int, val: int) -> None:
        for i in range(4):
            self.write_byte(addr + i, (val >> (8 * i)) & 0xFF)


def decode_and_step(w: int, st: RefState) -> None:
    """Decode a raw 32-bit AArch64 word and step RefState by 1 instruction."""
    w &= MASK32
    if w == 0xD503201F:  # NOP
        st.pc = (st.pc + 4) & MASK64
        return

    op6 = (w >> 26) & 0x3F
    op8 = (w >> 24) & 0xFF
    op9 = (w >> 23) & 0x1FF
    op10 = (w >> 22) & 0x3FF
    op11 = (w >> 21) & 0x7FF
    op22 = (w >> 10) & 0x3FFFFF
    mid6 = (w >> 10) & 0x3F
    rd = w & 0x1F
    rn = (w >> 5) & 0x1F
    rm = (w >> 16) & 0x1F

    # B / BL
    if op6 == 0x05:
        off = _sign_extend((w & 0x03FFFFFF) << 2, 28)
        st.pc = (st.pc + off) & MASK64
        return
    if op6 == 0x25:
        off = _sign_extend((w & 0x03FFFFFF) << 2, 28)
        st.set_reg(30, (st.pc + 4) & MASK64)
        st.pc = (st.pc + off) & MASK64
        return

    # B.cond
    if op8 == 0x54 and ((w >> 4) & 1) == 0:
        cond = w & 0xF
        if eval_cond(cond, st.flag_n, st.flag_z, st.flag_c, st.flag_v):
            off = _sign_extend(((w >> 5) & 0x7FFFF) << 2, 21)
            st.pc = (st.pc + off) & MASK64
        else:
            st.pc = (st.pc + 4) & MASK64
        return

    # CBZ / CBNZ (64-bit)
    if op8 == 0xB4:
        if st.get_reg(rd) == 0:
            off = _sign_extend(((w >> 5) & 0x7FFFF) << 2, 21)
            st.pc = (st.pc + off) & MASK64
        else:
            st.pc = (st.pc + 4) & MASK64
        return
    if op8 == 0xB5:
        if st.get_reg(rd) != 0:
            off = _sign_extend(((w >> 5) & 0x7FFFF) << 2, 21)
            st.pc = (st.pc + off) & MASK64
        else:
            st.pc = (st.pc + 4) & MASK64
        return

    # MOVZ / MOVK
    if op9 == 0x1A5:
        imm16 = (w >> 5) & 0xFFFF
        hw = (w >> 21) & 0x3
        st.set_reg(rd, imm16 << (hw * 16))
        st.pc = (st.pc + 4) & MASK64
        return
    if op9 == 0x1E5:
        imm16 = (w >> 5) & 0xFFFF
        hw = (w >> 21) & 0x3
        shift = hw * 16
        mask = (~(0xFFFF << shift)) & MASK64
        val = (st.get_reg(rd) & mask) | (imm16 << shift)
        st.set_reg(rd, val)
        st.pc = (st.pc + 4) & MASK64
        return

    # ADD/SUB/SUBS immediate
    if op9 == 0x122:
        imm12 = (w >> 10) & 0xFFF
        sh = (w >> 22) & 1
        imm = imm12 << (12 if sh else 0)
        st.set_reg_sp(rd, (st.get_reg_sp(rn) + imm) & MASK64)
        st.pc = (st.pc + 4) & MASK64
        return
    if op9 == 0x1A2:
        imm12 = (w >> 10) & 0xFFF
        sh = (w >> 22) & 1
        imm = imm12 << (12 if sh else 0)
        st.set_reg_sp(rd, (st.get_reg_sp(rn) - imm) & MASK64)
        st.pc = (st.pc + 4) & MASK64
        return
    if op9 == 0x1E2:
        imm12 = (w >> 10) & 0xFFF
        sh = (w >> 22) & 1
        imm = imm12 << (12 if sh else 0)
        res, n, z, c, v = sub64_flags(st.get_reg_sp(rn), imm)
        st.set_reg(rd, res)
        st.flag_n, st.flag_z, st.flag_c, st.flag_v = n, z, c, v
        st.pc = (st.pc + 4) & MASK64
        return

    # Loads / Stores (unsigned scaled offset)
    if op10 == 0x3E5:  # LDR64
        imm12 = (w >> 10) & 0xFFF
        addr = (st.get_reg_sp(rn) + imm12 * 8) & MASK64
        st.set_reg(rd, st.read_u64(addr))
        st.pc = (st.pc + 4) & MASK64
        return
    if op10 == 0x3E4:  # STR64
        imm12 = (w >> 10) & 0xFFF
        addr = (st.get_reg_sp(rn) + imm12 * 8) & MASK64
        st.write_u64(addr, st.get_reg(rd))
        st.pc = (st.pc + 4) & MASK64
        return
    if op10 == 0x2E4:  # STR32
        imm12 = (w >> 10) & 0xFFF
        addr = (st.get_reg_sp(rn) + imm12 * 4) & MASK64
        st.write_u32(addr, st.get_reg(rd) & MASK32)
        st.pc = (st.pc + 4) & MASK64
        return
    if op10 == 0x0E5:  # LDRB
        imm12 = (w >> 10) & 0xFFF
        addr = (st.get_reg_sp(rn) + imm12) & MASK64
        st.set_reg(rd, st.read_byte(addr))
        st.pc = (st.pc + 4) & MASK64
        return
    if op10 == 0x0E4:  # STRB
        imm12 = (w >> 10) & 0xFFF
        addr = (st.get_reg_sp(rn) + imm12) & MASK64
        st.write_byte(addr, st.get_reg(rd) & 0xFF)
        st.pc = (st.pc + 4) & MASK64
        return

    # STP64 / LDP64 (signed offset, pre-index, post-index)
    if op10 in (0x2A4, 0x2A5, 0x2A6, 0x2A3):
        imm7 = (w >> 15) & 0x7F
        rt2 = (w >> 10) & 0x1F
        off = _sign_extend(imm7, 7) * 8
        base = st.get_reg_sp(rn)
        if op10 == 0x2A4:  # STP signed offset
            addr = (base + off) & MASK64
            st.write_u64(addr, st.get_reg(rd))
            st.write_u64((addr + 8) & MASK64, st.get_reg(rt2))
        elif op10 == 0x2A5:  # LDP signed offset
            addr = (base + off) & MASK64
            v1 = st.read_u64(addr)
            v2 = st.read_u64((addr + 8) & MASK64)
            st.set_reg(rd, v1)
            st.set_reg(rt2, v2)
        elif op10 == 0x2A6:  # STP pre-index
            addr = (base + off) & MASK64
            st.write_u64(addr, st.get_reg(rd))
            st.write_u64((addr + 8) & MASK64, st.get_reg(rt2))
            st.set_reg_sp(rn, addr)
        elif op10 == 0x2A3:  # LDP post-index
            v1 = st.read_u64(base)
            v2 = st.read_u64((base + 8) & MASK64)
            st.set_reg_sp(rn, (base + off) & MASK64)
            st.set_reg(rd, v1)
            st.set_reg(rt2, v2)
        st.pc = (st.pc + 4) & MASK64
        return

    # Register ALU & Bitwise
    if op11 == 0x458 and mid6 == 0:  # ADD reg
        st.set_reg(rd, (st.get_reg(rn) + st.get_reg(rm)) & MASK64)
        st.pc = (st.pc + 4) & MASK64
        return
    if op11 == 0x658 and mid6 == 0:  # SUB reg
        st.set_reg(rd, (st.get_reg(rn) - st.get_reg(rm)) & MASK64)
        st.pc = (st.pc + 4) & MASK64
        return
    if op11 == 0x758 and mid6 == 0:  # SUBS reg (includes CMP when rd==31)
        res, n, z, c, v = sub64_flags(st.get_reg(rn), st.get_reg(rm))
        st.set_reg(rd, res)
        st.flag_n, st.flag_z, st.flag_c, st.flag_v = n, z, c, v
        st.pc = (st.pc + 4) & MASK64
        return
    if op11 == 0x4D8 and mid6 == 0x1F:  # MUL
        st.set_reg(rd, (st.get_reg(rn) * st.get_reg(rm)) & MASK64)
        st.pc = (st.pc + 4) & MASK64
        return
    if op11 == 0x450 and mid6 == 0:  # AND reg
        st.set_reg(rd, st.get_reg(rn) & st.get_reg(rm))
        st.pc = (st.pc + 4) & MASK64
        return
    if op11 == 0x550 and mid6 == 0:  # ORR reg
        st.set_reg(rd, st.get_reg(rn) | st.get_reg(rm))
        st.pc = (st.pc + 4) & MASK64
        return
    if op11 == 0x650 and mid6 == 0:  # EOR reg
        st.set_reg(rd, st.get_reg(rn) ^ st.get_reg(rm))
        st.pc = (st.pc + 4) & MASK64
        return
    if op11 == 0x4D6 and mid6 == 0x08:  # LSLV
        sh = st.get_reg(rm) & 63
        st.set_reg(rd, (st.get_reg(rn) << sh) & MASK64)
        st.pc = (st.pc + 4) & MASK64
        return
    if op11 == 0x4D6 and mid6 == 0x09:  # LSRV
        sh = st.get_reg(rm) & 63
        st.set_reg(rd, (st.get_reg(rn) >> sh) & MASK64)
        st.pc = (st.pc + 4) & MASK64
        return
    if op11 == 0x4D6 and mid6 == 0x02:  # UDIV
        d = st.get_reg(rm)
        res = 0 if d == 0 else (st.get_reg(rn) // d)
        st.set_reg(rd, res)
        st.pc = (st.pc + 4) & MASK64
        return

    # RET
    if op22 == 0x3597C0 and rd == 0:
        st.pc = st.get_reg(rn)
        return

    raise RuntimeError(f"unsupported instruction word 0x{w:08x}")


def run_ref_program(
    words: List[int],
    init_regs: Dict[int, int],
    init_nzcv: int,
    init_scratch: bytes,
    jit_entry: int,
    jit_exit: int,
    scratch_addr: int,
    max_steps: int = 10000,
) -> RefState:
    regs = [0] * 31
    for r, v in init_regs.items():
        regs[r] = v & MASK64
    regs[30] = jit_exit

    st = RefState(
        regs=regs,
        sp=0x00007FFF00001000,  # virtual 16B-aligned stack base
        pc=jit_entry,
        flag_n=bool(init_nzcv & 8),
        flag_z=bool(init_nzcv & 4),
        flag_c=bool(init_nzcv & 2),
        flag_v=bool(init_nzcv & 1),
        scratch_base=scratch_addr,
        scratch=bytearray(init_scratch.ljust(SCRATCH_SIZE, b"\x00")[:SCRATCH_SIZE]),
        stack_mem={},
    )

    steps = 0
    while st.pc != jit_exit:
        if steps >= max_steps:
            raise RuntimeError(f"reference execution exceeded {max_steps} steps")
        off = st.pc - jit_entry
        if off < 0 or off % 4 != 0 or (off // 4) >= len(words):
            raise RuntimeError(f"PC 0x{st.pc:016x} escaped JIT window [0x{jit_entry:016x}, 0x{jit_exit:016x})")
        decode_and_step(words[off // 4], st)
        steps += 1
    return st


# ---------------------------------------------------------------------------
# Direct Source Cross-Check against encode.rt and Arm64/Isa.lean
# ---------------------------------------------------------------------------


def verify_source_encodings(repo_root: Path) -> Tuple[int, List[str], List[str]]:
    """
    Parse rattle/compiler/backend/arm64/src/encode.rt and arm64-model/Arm64/Isa.lean
    directly and compare their bit-level encoding formulas against our independent
    ARMv8-A reference encoder.
    Returns: (num_checks, discrepancies, coverage_notes)
    """
    encode_rt_path = repo_root / "rattle/compiler/backend/arm64/src/encode.rt"
    isa_lean_path = repo_root / "arm64-model/Arm64/Isa.lean"

    encode_rt = encode_rt_path.read_text()
    isa_lean = isa_lean_path.read_text()

    discrepancies: List[str] = []
    notes: List[str] = []
    checks = 0

    # 1. Extract and evaluate exact return expressions from encode.rt functions
    rt_fn_exprs: Dict[str, str] = {}
    fn_pat = re.compile(
        r"pub fn (enc_[a-z0-9_]+)\([^)]*\)[^{]*\{(.*?)\n\}",
        re.DOTALL,
    )
    for m in fn_pat.finditer(encode_rt):
        name, body = m.group(1), m.group(2)
        lines = [ln.strip() for ln in body.strip().splitlines() if ln.strip() and not ln.strip().startswith("//")]
        if lines:
            expr = lines[-1]
            if expr.startswith("Ok(") and expr.endswith(")"):
                expr = expr[3:-1].strip()
            rt_fn_exprs[name] = expr

    def eval_rt_expr(fn_name: str, env: Dict[str, int]) -> int:
        expr = rt_fn_exprs[fn_name]
        py_expr = expr.replace(".code()", "")
        py_expr = re.sub(r"\bas u32\b", "", py_expr)
        # Strip numeric underscores (e.g. 0xd280_0000 -> 0xd2800000)
        py_expr = re.sub(r"(0x[0-9a-fA-F_]+)", lambda mm: mm.group(1).replace("_", ""), py_expr)
        return int(eval(py_expr, {"__builtins__": {}}, env)) & MASK32

    rt_vectors = [
        ("enc_movz", {"hw": 2, "imm16": 0xABCD, "rd": 5}, enc_movz(5, 0xABCD, 32)),
        ("enc_movk", {"hw": 3, "imm16": 0x1234, "rd": 19}, enc_movk(19, 0x1234, 48)),
        ("enc_add_imm", {"sh": 1, "imm12": 0x42, "rn": 31, "rd": 3}, enc_add_imm(3, 31, 0x42, True)),
        ("enc_sub_imm", {"sh": 0, "imm12": 32, "rn": 31, "rd": 31}, enc_sub_imm(31, 31, 32, False)),
        ("enc_subs_imm", {"sh": 1, "imm12": 0xFFF, "rn": 7, "rd": 31}, enc_subs_imm(31, 7, 0xFFF, True)),
        ("enc_add_reg", {"rd": 1, "rn": 2, "rm": 27}, enc_add_reg(1, 2, 27)),
        ("enc_sub_reg", {"rd": 4, "rn": 5, "rm": 6}, enc_sub_reg(4, 5, 6)),
        ("enc_subs_reg", {"rd": 7, "rn": 8, "rm": 9}, enc_subs_reg(7, 8, 9)),
        ("enc_cmp_reg", {"rn": 11, "rm": 28}, enc_cmp_reg(11, 28)),
        ("enc_mul", {"rd": 9, "rn": 10, "rm": 11}, enc_mul(9, 10, 11)),
        ("enc_and_reg", {"rd": 12, "rn": 13, "rm": 14}, enc_and_reg(12, 13, 14)),
        ("enc_orr_reg", {"rd": 15, "rn": 16, "rm": 17}, enc_orr_reg(15, 16, 17)),
        ("enc_eor_reg", {"rd": 20, "rn": 21, "rm": 22}, enc_eor_reg(20, 21, 22)),
        ("enc_lsl_reg", {"rd": 0, "rn": 1, "rm": 2}, enc_lsl_reg(0, 1, 2)),
        ("enc_lsr_reg", {"rd": 3, "rn": 4, "rm": 5}, enc_lsr_reg(3, 4, 5)),
        ("enc_udiv", {"rd": 6, "rn": 7, "rm": 8}, enc_udiv(6, 7, 8)),
        ("enc_ldr64", {"imm12": 7, "rn": 16, "rt": 0}, enc_ldr64(0, 16, 56)),
        ("enc_str64", {"imm12": 15, "rn": 16, "rt": 31}, enc_str64(31, 16, 120)),
        ("enc_str32", {"imm12": 9, "rn": 16, "rt": 2}, enc_str32(2, 16, 36)),
        ("enc_ldrb8", {"imm12": 17, "rn": 16, "rt": 4}, enc_ldrb(4, 16, 17)),
        ("enc_strb8", {"imm12": 255, "rn": 16, "rt": 5}, enc_strb(5, 16, 255)),
        ("enc_stp_off", {"imm7": (-2) & 0x7F, "rt2": 2, "rn": 16, "rt1": 1}, enc_stp64_off(1, 2, 16, -16)),
        ("enc_ldp_off", {"imm7": 4, "rt2": 4, "rn": 16, "rt1": 3}, enc_ldp64_off(3, 4, 16, 32)),
        ("enc_stp_pre", {"imm7": (-4) & 0x7F, "rt2": 30, "rn": 31, "rt1": 29}, enc_stp64_pre(29, 30, 31, -32)),
        ("enc_ldp_post", {"imm7": 4, "rt2": 30, "rn": 31, "rt1": 29}, enc_ldp64_post(29, 30, 31, 32)),
        ("enc_b", {"imm26": (-3) & 0x03FFFFFF}, enc_b(-3)),
        ("enc_bl", {"imm26": 12}, enc_bl(12)),
        ("enc_b_cond", {"cond": 0xC, "imm19": (-5) & 0x7FFFF}, enc_b_cond(0xC, -5)),
        ("enc_ret", {"rn": 30}, enc_ret(30)),
    ]

    for fn_name, env, ref_word in rt_vectors:
        checks += 1
        if fn_name not in rt_fn_exprs:
            discrepancies.append(f"encode.rt missing {fn_name}")
            continue
        actual = eval_rt_expr(fn_name, env)
        if actual != ref_word:
            discrepancies.append(
                f"encode.rt {fn_name} mismatch: got 0x{actual:08x}, expected 0x{ref_word:08x}"
            )

    # Check x18 rejection in encode.rt Reg::gpr
    checks += 1
    if '18 => Err(' not in encode_rt:
        discrepancies.append("encode.rt Reg::gpr does not explicitly reject register 18")

    # 2. Parse Arm64/Isa.lean encodeBV bitvector concatenations and evaluate concrete vectors!
    bv_block_m = re.search(
        r"def encodeBV : Instr → BitVec 32\n(.*?)\n\ndef encode",
        isa_lean,
        re.DOTALL,
    )
    if not bv_block_m:
        discrepancies.append("Arm64/Isa.lean: could not locate def encodeBV")
        return checks, discrepancies, notes

    lean_clauses: Dict[str, Tuple[List[str], str]] = {}
    for line in bv_block_m.group(1).splitlines():
        line = line.strip()
        if not line.startswith("| ."):
            continue
        lhs, rhs = line[3:].split("=>", 1)
        parts = lhs.strip().split()
        ctor, params = parts[0], parts[1:]
        lean_clauses[ctor] = (params, rhs.strip())

    def eval_lean_bv(ctor: str, env: Dict[str, Tuple[int, int]]) -> int:
        _, rhs = lean_clauses[ctor]
        acc = 0
        total_bits = 0
        for tok in [t.strip() for t in rhs.split("++")]:
            if "#" in tok:
                v_str, w_str = tok.split("#")
                val = int(v_str, 0)
                width = int(w_str)
            else:
                val, width = env[tok]
            acc = (acc << width) | (val & ((1 << width) - 1))
            total_bits += width
        assert total_bits == 32, f"Isa.lean .{ctor} produced {total_bits} bits != 32"
        return acc

    lean_vectors = [
        ("movz", {"rd": (5, 5), "imm16": (0xABCD, 16), "hw": (2, 2)}, enc_movz(5, 0xABCD, 32)),
        ("movk", {"rd": (19, 5), "imm16": (0x1234, 16), "hw": (3, 2)}, enc_movk(19, 0x1234, 48)),
        ("addImm", {"rd": (3, 5), "rn": (31, 5), "imm12": (0x42, 12), "sh": (1, 1)}, enc_add_imm(3, 31, 0x42, True)),
        ("subImm", {"rd": (31, 5), "rn": (31, 5), "imm12": (32, 12), "sh": (0, 1)}, enc_sub_imm(31, 31, 32, False)),
        ("subsImm", {"rd": (31, 5), "rn": (7, 5), "imm12": (0xFFF, 12), "sh": (1, 1)}, enc_subs_imm(31, 7, 0xFFF, True)),
        ("addReg", {"rd": (1, 5), "rn": (2, 5), "rm": (27, 5)}, enc_add_reg(1, 2, 27)),
        ("subReg", {"rd": (4, 5), "rn": (5, 5), "rm": (6, 5)}, enc_sub_reg(4, 5, 6)),
        ("mul", {"rd": (9, 5), "rn": (10, 5), "rm": (11, 5)}, enc_mul(9, 10, 11)),
        ("andReg", {"rd": (12, 5), "rn": (13, 5), "rm": (14, 5)}, enc_and_reg(12, 13, 14)),
        ("orrReg", {"rd": (15, 5), "rn": (16, 5), "rm": (17, 5)}, enc_orr_reg(15, 16, 17)),
        ("eorReg", {"rd": (20, 5), "rn": (21, 5), "rm": (22, 5)}, enc_eor_reg(20, 21, 22)),
        ("lslReg", {"rd": (0, 5), "rn": (1, 5), "rm": (2, 5)}, enc_lsl_reg(0, 1, 2)),
        ("lsrReg", {"rd": (3, 5), "rn": (4, 5), "rm": (5, 5)}, enc_lsr_reg(3, 4, 5)),
        ("udiv", {"rd": (6, 5), "rn": (7, 5), "rm": (8, 5)}, enc_udiv(6, 7, 8)),
        ("cmpReg", {"rn": (11, 5), "rm": (28, 5)}, enc_cmp_reg(11, 28)),
        ("ldr64", {"rt": (0, 5), "rn": (16, 5), "imm12": (7, 12)}, enc_ldr64(0, 16, 56)),
        ("str64", {"rt": (31, 5), "rn": (16, 5), "imm12": (15, 12)}, enc_str64(31, 16, 120)),
        ("str32", {"rt": (2, 5), "rn": (16, 5), "imm12": (9, 12)}, enc_str32(2, 16, 36)),
        ("b", {"imm26": ((-3) & 0x03FFFFFF, 26)}, enc_b(-3)),
        ("bl", {"imm26": (12, 26)}, enc_bl(12)),
        ("bCond", {"cond": (0xC, 4), "imm19": ((-5) & 0x7FFFF, 19)}, enc_b_cond(0xC, -5)),
        ("ret", {"rn": (30, 5)}, enc_ret(30)),
    ]

    for ctor, env, ref_word in lean_vectors:
        checks += 1
        if ctor not in lean_clauses:
            discrepancies.append(f"Arm64/Isa.lean missing constructor .{ctor}")
            continue
        lean_word = eval_lean_bv(ctor, env)
        if lean_word != ref_word:
            discrepancies.append(
                f"Arm64/Isa.lean .{ctor} mismatch: lean=0x{lean_word:08x}, ref/encode.rt=0x{ref_word:08x}"
            )

    # Document exact subset coverage differences (informational, not encoding bugs)
    for ext_name, src in [
        ("SubsReg (general rd != XZR)", "in encode.rt; Isa.lean currently specializes rd=XZR as cmpReg"),
        ("Ldrb / Strb", "in encode.rt (enc_ldrb8/enc_strb8); not yet in Isa.lean"),
        ("Stp64 / Ldp64", "in encode.rt (enc_stp_{off,pre}/enc_ldp_{off,post}); not yet in Isa.lean"),
        ("Cbz / Cbnz / Nop", "standard ARMv8-A Stage-0 encodings; not yet in encode.rt or Isa.lean (asm.rt lowers cbnz_via_cmp)"),
    ]:
        notes.append(f"{ext_name}: {src}")

    return checks, discrepancies, notes


# ---------------------------------------------------------------------------
# Hardware Runner Batch Driver
# ---------------------------------------------------------------------------


@dataclass
class TestCase:
    name: str
    insns: List[int]
    init_regs: Dict[int, int]
    init_nzcv: int = 0
    init_scratch: bytes = b""
    scratch_reg: Optional[int] = None
    scratch_off: int = 0


def parse_hw_line(line: str) -> Dict[str, object]:
    out: Dict[str, object] = {}
    regs: Dict[int, int] = {}
    for tok in line.strip().split():
        k, v = tok.split("=", 1)
        if k.startswith("x") and k[1:].isdigit():
            regs[int(k[1:])] = int(v, 16)
        elif k == "nzcv":
            out["nzcv"] = int(v, 16)
        elif k in ("jit_entry", "jit_exit", "scratch_addr"):
            out[k] = int(v, 16)
        elif k in ("x18_preserved", "sp_preserved", "sp_aligned"):
            out[k] = int(v, 10)
        elif k == "scratch":
            out["scratch"] = bytes.fromhex(v)
    out["regs"] = regs
    return out


def run_batch_hw(runner: Path, cases: List[TestCase]) -> List[Dict[str, object]]:
    lines = []
    for tc in cases:
        parts = []
        for r, v in sorted(tc.init_regs.items()):
            parts.append(f"x{r}=0x{v & MASK64:x}")
        if tc.init_nzcv:
            parts.append(f"nzcv=0x{tc.init_nzcv:x}")
        if tc.scratch_reg is not None:
            parts.append(f"scratch_reg={tc.scratch_reg}")
            if tc.scratch_off:
                parts.append(f"scratch_off=0x{tc.scratch_off:x}")
        if tc.init_scratch:
            parts.append(f"mem={tc.init_scratch.hex()}")
        parts.append("insns=" + ",".join(f"{w:08x}" for w in tc.insns))
        lines.append(" ".join(parts))

    proc = subprocess.run(
        [str(runner), "--batch"],
        input="\n".join(lines) + "\n",
        text=True,
        capture_output=True,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"jit_runner failed (rc={proc.returncode}): {proc.stderr}")
    out_lines = [ln for ln in proc.stdout.splitlines() if ln.strip()]
    if len(out_lines) != len(cases):
        raise RuntimeError(f"jit_runner returned {len(out_lines)} lines for {len(cases)} cases")
    return [parse_hw_line(ln) for ln in out_lines]


def compare_hw_vs_ref(tc: TestCase, hw: Dict[str, object]) -> List[str]:
    errs: List[str] = []
    if hw["x18_preserved"] != 1:
        errs.append("x18_preserved != 1")
    if hw["sp_preserved"] != 1:
        errs.append("sp_preserved != 1")
    if hw["sp_aligned"] != 1:
        errs.append("sp_aligned != 1")

    init_regs = dict(tc.init_regs)
    scratch_addr = int(hw["scratch_addr"])  # type: ignore[arg-type]
    if tc.scratch_reg is not None:
        init_regs[tc.scratch_reg] = (scratch_addr + tc.scratch_off) & MASK64

    ref = run_ref_program(
        words=tc.insns,
        init_regs=init_regs,
        init_nzcv=tc.init_nzcv,
        init_scratch=tc.init_scratch,
        jit_entry=int(hw["jit_entry"]),      # type: ignore[arg-type]
        jit_exit=int(hw["jit_exit"]),        # type: ignore[arg-type]
        scratch_addr=scratch_addr,
    )

    hw_regs: Dict[int, int] = hw["regs"]  # type: ignore[assignment]
    for r in TEST_GPRS + [30]:
        if hw_regs[r] != ref.regs[r]:
            errs.append(f"x{r}: hw=0x{hw_regs[r]:016x} ref=0x{ref.regs[r]:016x}")
    if hw["nzcv"] != ref.nzcv:
        errs.append(f"nzcv: hw=0x{hw['nzcv']:x} ref=0x{ref.nzcv:x}")
    hw_scratch: bytes = hw["scratch"]  # type: ignore[assignment]
    if hw_scratch != bytes(ref.scratch):
        # Find first differing byte
        for i, (a, b) in enumerate(zip(hw_scratch, ref.scratch)):
            if a != b:
                errs.append(f"scratch[{i}]: hw=0x{a:02x} ref=0x{b:02x}")
                break
    return errs


# ---------------------------------------------------------------------------
# Oracle Self-Tests (Hand-Solved Examples & Negative Mutation Checks)
# ---------------------------------------------------------------------------


def run_oracle_self_tests(runner: Path) -> int:
    """Verify hand-worked examples and confirm oracle rejects plausible bugs."""
    passed = 0

    # 1. Hand-worked encoding checks
    assert enc_movz(0, 42, 0) == 0xD2800540
    assert enc_add_reg(0, 1, 2) == 0x8B020020
    assert enc_subs_reg(0, 1, 2) == 0xEB020020
    assert enc_ret(30) == 0xD65F03C0
    assert enc_nop() == 0xD503201F
    passed += 5

    # 2. Encoder must reject Darwin-reserved x18, bad alignments, bad shifts
    for bad_call in [
        lambda: enc_movz(18, 1, 0),
        lambda: enc_add_reg(0, 18, 1),
        lambda: enc_add_reg(0, 1, 18),
        lambda: enc_ldr64(0, 16, 4),      # not 8-byte aligned
        lambda: enc_stp64_off(0, 1, 16, 4),
        lambda: enc_stp64_off(0, 1, 16, 512),  # out of -512..=504
        lambda: enc_movz(0, 1, 8),        # invalid shift
    ]:
        try:
            bad_call()
            raise AssertionError("expected ValueError for invalid encoding")
        except ValueError:
            passed += 1

    # 3. Comparator rejects a plausible flag bug (C = a > b instead of a >= b on 5 - 5)
    tc_eq = TestCase("neg_flag", [enc_subs_reg(0, 1, 2)], {1: 5, 2: 5})
    hw_eq = run_batch_hw(runner, [tc_eq])[0]
    assert hw_eq["nzcv"] == 0x6  # Z=1, C=1
    wrong_hw = dict(hw_eq)
    wrong_hw["nzcv"] = 0x4       # buggy model missing C=1 when a==b
    assert compare_hw_vs_ref(tc_eq, wrong_hw), "comparator failed to reject buggy C flag"
    passed += 1

    # 4. Comparator rejects treating x31 as writable instead of XZR discard
    tc_xzr = TestCase("neg_xzr", [enc_add_reg(31, 1, 2)], {1: 7, 2: 9})
    hw_xzr = run_batch_hw(runner, [tc_xzr])[0]
    wrong_regs = dict(hw_xzr["regs"])  # type: ignore[arg-type]
    wrong_regs[0] = 16
    wrong_hw2 = dict(hw_xzr, regs=wrong_regs)
    assert compare_hw_vs_ref(tc_xzr, wrong_hw2), "comparator failed to reject reg mismatch"
    passed += 1

    # 5. Live hardware negative test: unbalanced SP is caught safely as sp_preserved=0
    tc_bad_sp = TestCase("neg_unbalanced_sp", [enc_sub_imm(31, 31, 16)], {})
    hw_bad_sp = run_batch_hw(runner, [tc_bad_sp])[0]
    assert hw_bad_sp["sp_preserved"] == 0, "runner failed to catch unbalanced SP"
    assert hw_bad_sp["x18_preserved"] == 1
    assert compare_hw_vs_ref(tc_bad_sp, hw_bad_sp), "comparator must flag sp_preserved=0"
    passed += 1

    return passed


# ---------------------------------------------------------------------------
# Test Vector Suite Construction (Edge Cases + Exhaustive + Randomized)
# ---------------------------------------------------------------------------


def build_test_suite() -> List[TestCase]:
    cases: List[TestCase] = []

    # --- Group 1: MOVZ & MOVK ---
    for hw_idx, shift in enumerate((0, 16, 32, 48)):
        for imm in (0x0000, 0x0001, 0x7FFF, 0x8000, 0xFFFF):
            cases.append(TestCase(
                f"movz_s{shift}_0x{imm:04x}",
                [enc_movz(0, imm, shift)],
                {0: 0xDEADBEEFCAFEBABE},
                init_nzcv=0xA,
            ))
            cases.append(TestCase(
                f"movk_s{shift}_0x{imm:04x}",
                [enc_movk(19 + hw_idx, imm, shift)],
                {19 + hw_idx: 0x0123456789ABCDEF},
                init_nzcv=0x5,
            ))
    # Full 64-bit constant build + XZR discard
    cases.append(TestCase(
        "movz_movk_64bit_full",
        [
            enc_movz(28, 0xBEEF, 0),
            enc_movk(28, 0xDEAD, 16),
            enc_movk(28, 0xCAFE, 32),
            enc_movk(28, 0x1337, 48),
            enc_movz(31, 0xFFFF, 0),
            enc_movk(31, 0xAAAA, 16),
        ],
        {28: 0},
        init_nzcv=0xF,
    ))

    # --- Group 2: ADD / SUB / SUBS immediate ---
    for base in (0, 1, 0xFFF, (1 << 63) - 1, 1 << 63, (1 << 64) - 1):
        for sh in (False, True):
            imm = 1 if not sh else 0xFFF
            cases.append(TestCase(
                f"add_imm_0x{base:x}_sh{int(sh)}",
                [enc_add_imm(0, 1, imm, sh)],
                {1: base},
                init_nzcv=0x9,
            ))
            cases.append(TestCase(
                f"sub_imm_0x{base:x}_sh{int(sh)}",
                [enc_sub_imm(2, 1, imm, sh)],
                {1: base},
                init_nzcv=0x6,
            ))
            cases.append(TestCase(
                f"subs_imm_0x{base:x}_sh{int(sh)}",
                [enc_subs_imm(3, 1, imm, sh)],
                {1: base},
                init_nzcv=0x0,
            ))
    # SUBS immediate to XZR (CMP imm) + SP roundtrip
    cases.append(TestCase(
        "subs_imm_xzr_and_sp_roundtrip",
        [
            enc_subs_imm(31, 0, 42, False),
            enc_sub_imm(31, 31, 32, False),
            enc_add_imm(31, 31, 32, False),
        ],
        {0: 42},
    ))

    # --- Group 3: Exhaustive 7x7 Edge-Case Matrix for SUBS reg (all NZCV corners!) ---
    subs_edges = [
        0, 1, 2,
        (1 << 63) - 1,
        1 << 63,
        (1 << 64) - 2,
        (1 << 64) - 1,
    ]
    for i, a in enumerate(subs_edges):
        for j, b in enumerate(subs_edges):
            cases.append(TestCase(
                f"subs_reg_edge_{i}_{j}",
                [enc_subs_reg(0, 1, 2)],
                {1: a, 2: b, 0: 0x5555555555555555},
                init_nzcv=0xF if (i + j) % 2 == 0 else 0x0,
            ))

    # ADD/SUB/CMP reg edge cases, XZR reads/writes, aliasing, high regs
    for idx, (a, b) in enumerate([
        (0, 0), (1, (1 << 64) - 1), ((1 << 63) - 1, 1),
        (1 << 63, 1 << 63), ((1 << 64) - 1, (1 << 64) - 1),
        (0x123456789ABCDEF0, 0xFEDCBA9876543210),
    ]):
        cases.append(TestCase(
            f"add_sub_cmp_reg_{idx}",
            [
                enc_add_reg(20, 1, 2),
                enc_sub_reg(21, 1, 2),
                enc_add_reg(31, 1, 2),   # XZR discard
                enc_sub_reg(22, 31, 2),  # 0 - b
                enc_add_reg(23, 1, 31),  # a + 0
                enc_cmp_reg(1, 2),       # sets NZCV, discards result
            ],
            {1: a, 2: b},
            init_nzcv=0x5,
        ))

    # --- Group 4: MUL, AND, ORR, EOR, LSL, LSR, UDIV ---
    for idx, (a, b) in enumerate([
        (0, 0), (0, (1 << 64) - 1), (1, 1 << 63),
        ((1 << 64) - 1, (1 << 64) - 1),
        (0x100000001, 0x100000001),
        (0xAAAAAAAAAAAAAAAA, 0x5555555555555555),
        (0xF0F0F0F00F0F0F0F, 0x0FF00FF0F00FF00F),
        ((1 << 63) - 1, 3),
    ]):
        cases.append(TestCase(
            f"alu_mul_bit_{idx}",
            [
                enc_mul(3, 1, 2),
                enc_and_reg(4, 1, 2),
                enc_orr_reg(5, 1, 2),
                enc_eor_reg(6, 1, 2),
                enc_mul(31, 1, 2),       # XZR discard
                enc_and_reg(7, 1, 31),   # a & 0 == 0
                enc_orr_reg(8, 31, 2),   # 0 | b == b
                enc_eor_reg(9, 1, 1),    # a ^ a == 0
            ],
            {1: a, 2: b},
            init_nzcv=0xC,
        ))
    # Shifts (including >= 64 modulo-64 behavior) & UDIV (including div-by-0 -> 0)
    for sh in (0, 1, 7, 31, 32, 63, 64, 65, 127):
        cases.append(TestCase(
            f"lsl_lsr_sh{sh}",
            [enc_lsl_reg(3, 1, 2), enc_lsr_reg(4, 1, 2)],
            {1: 0x8000000012345679, 2: sh},
            init_nzcv=0x3,
        ))
    for num, den in [(42, 0), (0, 0), (0, 7), ((1 << 64) - 1, 1), ((1 << 64) - 1, 2), (1000000, 13)]:
        cases.append(TestCase(
            f"udiv_{num}_{den}",
            [enc_udiv(3, 1, 2)],
            {1: num, 2: den},
        ))

    # --- Group 5: LDR64, STR64, STR32, LDRB, STRB (aligned, unaligned, endianness, XZR, SP) ---
    pattern = bytes((i * 37 + 13) & 0xFF for i in range(SCRATCH_SIZE))
    for off in (0, 8, 64, 248):
        cases.append(TestCase(
            f"ldr64_str64_off{off}",
            [
                enc_ldr64(0, 16, off),
                enc_str64(1, 16, off),
                enc_ldr64(2, 16, off),
                enc_ldr64(31, 16, off),  # load into XZR -> discard
            ],
            {1: 0x0123456789ABCDEF, 2: 0},
            init_scratch=pattern,
            scratch_reg=16,
        ))
    # Unaligned base pointers for LDR64/STR64 (Apple Silicon allows unaligned access!)
    for misalign in (1, 3, 5, 7):
        cases.append(TestCase(
            f"ldr64_str64_unaligned_plus{misalign}",
            [
                enc_ldr64(0, 16, 0),
                enc_str64(1, 16, 8),
                enc_ldr64(2, 16, 8),
            ],
            {1: 0xFFEEDDCCBBAA9988},
            init_scratch=pattern,
            scratch_reg=16,
            scratch_off=misalign,
        ))
    # LDRB / STRB + zero-extension into dirty 64-bit register + endianness cross-check + STR32
    cases.append(TestCase(
        "ldrb_strb_zext_endian_str32",
        [
            enc_str64(0, 16, 0),         # write 8 bytes LE at [0..7]
            enc_ldrb(1, 16, 0),          # expect 0x88 (zero-extended!)
            enc_ldrb(2, 16, 1),          # expect 0x77
            enc_ldrb(3, 16, 7),          # expect 0x11
            enc_strb(4, 16, 3),          # overwrite byte 3 with 0xFF
            enc_ldr64(5, 16, 0),         # observe mutated 64-bit word
            enc_strb(31, 16, 2),         # store 0 from XZR at byte 2
            enc_str32(6, 16, 16),        # 32-bit store at offset 16
            enc_ldr64(7, 16, 16),        # verify upper 32 bits preserved!
            enc_ldrb(8, 16, 255),        # last byte of scratch
            enc_strb(4, 16, 255),
        ],
        {
            0: 0x1122334455667788,
            1: MASK64,
            2: MASK64,
            3: MASK64,
            4: 0xABCDEF00000000FF,
            6: 0xDEADBEEF12345678,
        },
        init_scratch=pattern,
        scratch_reg=16,
    ))
    # Scratch passed in x0 instead of x16
    cases.append(TestCase(
        "scratch_in_x0",
        [enc_str64(1, 0, 16), enc_ldr64(2, 0, 16)],
        {1: 0xCAFEBABE12345678},
        init_scratch=pattern,
        scratch_reg=0,
    ))

    # --- Group 6: STP64 & LDP64 (positive/zero/negative signed offset, pre/post index, SP) ---
    for off in (-64, -16, 0, 16, 64):
        cases.append(TestCase(
            f"stp_ldp_off_{off}",
            [
                enc_stp64_off(1, 2, 16, off),
                enc_ldp64_off(3, 4, 16, off),
                enc_stp64_off(31, 1, 16, off + 16),  # XZR as rt1
                enc_ldp64_off(5, 6, 16, off + 16),
            ],
            {1: 0x1111222233334444, 2: 0x5555666677778888},
            init_scratch=pattern,
            scratch_reg=16,
            scratch_off=128,
        ))
    # Pre-index STP + Post-index LDP on GPR base and on SP
    cases.append(TestCase(
        "stp_pre_ldp_post_gpr",
        [
            enc_stp64_pre(1, 2, 16, -16),
            enc_stp64_pre(3, 4, 16, -16),
            enc_ldp64_post(5, 6, 16, 16),
            enc_ldp64_post(7, 8, 16, 16),
        ],
        {
            1: 0xAAAA000000000001,
            2: 0xBBBB000000000002,
            3: 0xCCCC000000000003,
            4: 0xDDDD000000000004,
        },
        init_scratch=pattern,
        scratch_reg=16,
        scratch_off=128,
    ))
    cases.append(TestCase(
        "stp_pre_ldp_post_sp",
        [
            enc_stp64_pre(1, 2, 31, -32),
            enc_str64(3, 31, 16),
            enc_ldr64(4, 31, 16),
            enc_ldp64_post(5, 6, 31, 32),
        ],
        {1: 0x1020304050607080, 2: 0x90A0B0C0D0E0F000, 3: 0x4242424242424242},
    ))

    # --- Group 7: Exhaustive B.cond (ALL 15 conditions x ALL 16 NZCV states = 240 tests!) ---
    for cond, cname in COND_NAMES.items():
        for nzcv in range(16):
            cases.append(TestCase(
                f"bcond_{cname}_nzcv{nzcv:x}",
                [
                    enc_b_cond(cond, 2),   # if taken, skip next instruction
                    enc_movz(0, 0x1111, 0),
                    enc_add_imm(0, 0, 1),
                ],
                {0: 0x2222},
                init_nzcv=nzcv,
            ))

    # Forward B, backward B.cond loop (sum 1..10 = 55), CBZ & CBNZ (forward + backward + XZR)
    cases.append(TestCase(
        "b_forward_skip",
        [
            enc_movz(0, 10, 0),
            enc_b(2),
            enc_movz(0, 999, 0),
            enc_add_imm(0, 0, 5),
        ],
        {},
    ))
    cases.append(TestCase(
        "bcond_backward_sum_1_to_10",
        [
            enc_movz(0, 0, 0),          # 0: sum = 0
            enc_movz(1, 10, 0),         # 1: i = 10
            enc_add_reg(0, 0, 1),       # 2: loop: sum += i
            enc_subs_imm(1, 1, 1),      # 3: i -= 1 (sets flags)
            enc_b_cond(0x1, -2),        # 4: b.ne loop (offset -2 insns -> idx 2)
        ],
        {},
    ))
    for label, val in [
        ("zero", 0), ("one", 1), ("hi32", 1 << 32), ("msb", 1 << 63), ("all1", MASK64)
    ]:
        cases.append(TestCase(
            f"cbz_{label}",
            [enc_cbz(1, 2), enc_movz(0, 0xAA, 0), enc_add_imm(0, 0, 1)],
            {0: 0, 1: val},
        ))
        cases.append(TestCase(
            f"cbnz_{label}",
            [enc_cbnz(1, 2), enc_movz(0, 0xBB, 0), enc_add_imm(0, 0, 1)],
            {0: 0, 1: val},
        ))
    # CBZ/CBNZ with XZR + backward CBNZ loop
    cases.append(TestCase(
        "cbz_cbnz_xzr_and_backward_loop",
        [
            enc_cbz(31, 2),             # 0: always taken -> idx 2
            enc_movz(9, 0xDEAD, 0),     # 1: skipped
            enc_cbnz(31, 2),            # 2: never taken -> idx 3
            enc_movz(0, 1, 0),          # 3: acc = 1
            enc_movz(1, 5, 0),          # 4: n = 5
            enc_add_reg(0, 0, 0),       # 5: loop: acc *= 2
            enc_sub_imm(1, 1, 1),       # 6: n -= 1
            enc_cbnz(1, -2),            # 7: cbnz x1, loop (-> idx 5)
        ],
        {9: 0x42},
    ))

    # --- Group 8: BL, RET (x30 and non-x30), NOP ---
    cases.append(TestCase(
        "bl_forward_and_ret_x30",
        [
            enc_movz(0, 20, 0),         # 0
            enc_bl(2),                  # 1: call idx 3, sets x30 = entry + 8
            enc_b(3),                   # 2: jump to exit (idx 5)
            enc_add_imm(0, 0, 22),      # 3: helper: x0 += 22
            enc_ret(30),                # 4: return to idx 2
        ],
        {},
    ))
    cases.append(TestCase(
        "bl_backward_and_ret_x5",
        [
            enc_b(4),                   # 0: jump to main (idx 4)
            enc_mul(0, 0, 1),           # 1: helper: x0 *= x1
            enc_add_imm(5, 30, 0),      # 2: x5 = x30
            enc_ret(5),                 # 3: return via non-x30 register!
            enc_movz(0, 6, 0),          # 4: main
            enc_movz(1, 7, 0),          # 5
            enc_bl(-5),                 # 6: call idx 1 (6 - 5 = 1)
        ],
        {},
    ))
    cases.append(TestCase(
        "bl_standalone_lr_check",
        [
            enc_nop(),                  # 0
            enc_bl(1),                  # 1: branches to idx 2, x30 = entry + 8
            enc_add_imm(0, 0, 1),       # 2
        ],
        {0: 100},
    ))
    cases.append(TestCase(
        "nop_preserves_all_state",
        [enc_nop(), enc_nop(), enc_nop(), enc_nop()],
        {r: (0x0101010101010101 * (r + 1)) & MASK64 for r in TEST_GPRS},
        init_nzcv=0xB,
        init_scratch=pattern,
    ))

    # --- Group 9: Randomized Multi-Instruction Differential Fuzzing (120 programs) ---
    rng = random.Random(0xA64_0FAC1E)
    # Use x16 as fixed scratch pointer (middle of buffer so negative STP/LDP offsets are valid!)
    fuzz_gprs = [r for r in TEST_GPRS if r != 16]
    fuzz_srcs = fuzz_gprs + [31]  # include XZR!

    for prog_idx in range(120):
        init_regs: Dict[int, int] = {}
        for r in fuzz_gprs:
            if rng.random() < 0.35:
                init_regs[r] = rng.choice(EDGE_U64)
            else:
                init_regs[r] = rng.getrandbits(64)
        init_nzcv = rng.randrange(16)
        init_scratch = bytes(rng.getrandbits(8) for _ in range(SCRATCH_SIZE))

        n_insns = rng.randint(6, 16)
        insns: List[int] = []
        i = 0
        while i < n_insns:
            kind = rng.choice([
                "movz", "movk", "add_imm", "sub_imm", "subs_imm",
                "add_reg", "sub_reg", "subs_reg", "mul", "and", "orr", "eor",
                "lsl", "lsr", "udiv", "ldr64", "str64", "str32", "ldrb", "strb",
                "stp_off", "ldp_off", "b", "bcond", "cbz", "cbnz", "nop",
            ])
            rd = rng.choice(fuzz_srcs)
            rn = rng.choice(fuzz_srcs)
            rm = rng.choice(fuzz_srcs)

            if kind == "movz":
                insns.append(enc_movz(rd, rng.randrange(1 << 16), rng.choice((0, 16, 32, 48))))
            elif kind == "movk":
                insns.append(enc_movk(rd, rng.randrange(1 << 16), rng.choice((0, 16, 32, 48))))
            elif kind == "add_imm":
                insns.append(enc_add_imm(rng.choice(fuzz_gprs), rng.choice(fuzz_gprs), rng.randrange(0x1000), rng.choice((False, True))))
            elif kind == "sub_imm":
                insns.append(enc_sub_imm(rng.choice(fuzz_gprs), rng.choice(fuzz_gprs), rng.randrange(0x1000), rng.choice((False, True))))
            elif kind == "subs_imm":
                insns.append(enc_subs_imm(rd, rng.choice(fuzz_gprs), rng.randrange(0x1000), rng.choice((False, True))))
            elif kind == "add_reg":
                insns.append(enc_add_reg(rd, rn, rm))
            elif kind == "sub_reg":
                insns.append(enc_sub_reg(rd, rn, rm))
            elif kind == "subs_reg":
                insns.append(enc_subs_reg(rd, rn, rm))
            elif kind == "mul":
                insns.append(enc_mul(rd, rn, rm))
            elif kind == "and":
                insns.append(enc_and_reg(rd, rn, rm))
            elif kind == "orr":
                insns.append(enc_orr_reg(rd, rn, rm))
            elif kind == "eor":
                insns.append(enc_eor_reg(rd, rn, rm))
            elif kind == "lsl":
                insns.append(enc_lsl_reg(rd, rn, rm))
            elif kind == "lsr":
                insns.append(enc_lsr_reg(rd, rn, rm))
            elif kind == "udiv":
                insns.append(enc_udiv(rd, rn, rm))
            elif kind == "ldr64":
                insns.append(enc_ldr64(rd, 16, rng.randrange(0, 120, 8)))
            elif kind == "str64":
                insns.append(enc_str64(rn, 16, rng.randrange(0, 120, 8)))
            elif kind == "str32":
                insns.append(enc_str32(rn, 16, rng.randrange(0, 124, 4)))
            elif kind == "ldrb":
                insns.append(enc_ldrb(rd, 16, rng.randrange(0, 128)))
            elif kind == "strb":
                insns.append(enc_strb(rn, 16, rng.randrange(0, 128)))
            elif kind == "stp_off":
                insns.append(enc_stp64_off(rn, rm, 16, rng.randrange(-128, 112, 8)))
            elif kind == "ldp_off":
                # Avoid UNPREDICTABLE rt1 == rt2 (unless both are XZR)
                r1 = rng.choice(fuzz_gprs)
                r2 = rng.choice([r for r in fuzz_gprs if r != r1])
                insns.append(enc_ldp64_off(r1, r2, 16, rng.randrange(-128, 112, 8)))
            elif kind in ("b", "bcond", "cbz", "cbnz"):
                # Forward-only branch in random streams to guarantee termination
                rem = n_insns - i
                target = rng.randint(1, rem)
                if kind == "b":
                    insns.append(enc_b(target))
                elif kind == "bcond":
                    insns.append(enc_b_cond(rng.choice(list(COND_NAMES.keys())), target))
                elif kind == "cbz":
                    insns.append(enc_cbz(rn, target))
                else:
                    insns.append(enc_cbnz(rn, target))
            else:
                insns.append(enc_nop())
            i += 1

        cases.append(TestCase(
            f"fuzz_prog_{prog_idx:03d}",
            insns,
            init_regs,
            init_nzcv=init_nzcv,
            init_scratch=init_scratch,
            scratch_reg=16,
            scratch_off=128,
        ))

    return cases


def main() -> int:
    oracle_dir = Path(__file__).resolve().parent
    repo_root = oracle_dir.parent.parent
    runner = oracle_dir / "jit_runner"

    if not runner.exists():
        print("Building jit_runner...", file=sys.stderr)
        subprocess.run(["make", "-C", str(oracle_dir)], check=True)

    # 1. Source-level encoding cross-check (encode.rt <-> Arm64/Isa.lean <-> ref)
    enc_checks, enc_discrepancies, coverage_notes = verify_source_encodings(repo_root)
    print(f"[1/3] Encoding cross-check (encode.rt <-> Arm64/Isa.lean <-> ref): {enc_checks} checks, {len(enc_discrepancies)} discrepancies")
    for d in enc_discrepancies:
        print(f"  DISCREPANCY: {d}")
    for note in coverage_notes:
        print(f"  note: {note}")

    # 2. Oracle self-tests (hand-worked examples + negative bug-rejection tests)
    self_passed = run_oracle_self_tests(runner)
    print(f"[2/3] Oracle self-tests (hand-worked + negative mutation checks): {self_passed}/{self_passed} passed")

    # 3. Live Apple Silicon hardware differential testing
    cases = build_test_suite()
    hw_results = run_batch_hw(runner, cases)

    failures = 0
    for tc, hw in zip(cases, hw_results):
        errs = compare_hw_vs_ref(tc, hw)
        if errs:
            failures += 1
            print(f"  FAIL {tc.name}: " + "; ".join(errs))

    passed = len(cases) - failures
    total_insns = sum(len(tc.insns) for tc in cases)
    print(
        f"[3/3] Apple Silicon hardware differential suite: "
        f"{passed}/{len(cases)} passed, {failures} mismatches "
        f"({total_insns} instruction words executed on M-series silicon; "
        f"all 28 GPRs + x30 + NZCV + 256B scratch + x18/SP invariants verified)"
    )

    if enc_discrepancies or failures:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
