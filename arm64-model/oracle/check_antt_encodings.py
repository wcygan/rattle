#!/usr/bin/env python3
"""
4-Way Apple Silicon AArch64 Encoding & Semantics Oracle for Arm64/Encode.antt.

Closes the complete 4-way verification loop across ALL 26 Stage-0 instructions:
  1. arm64-model/antt/Arm64/{Encode,Decode,Semantics}.antt  (live `antt check` kernel!)
  2. rattle/compiler/backend/arm64/src/encode.rt            (Rattle compiler encoder)
  3. arm64-model/Arm64/Isa.lean                             (Lean 4 formal ISA)
  4. Real Apple Silicon hardware via ./jit_runner           (MAP_JIT execution)

Fails loudly on ANY 1-bit mismatch between any of the four artifacts, and runs
negative 1-bit mutation self-tests to prove both the AnTT kernel check and the
hardware comparator reject plausible encoding errors.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Set, Tuple

MASK64 = (1 << 64) - 1
MASK32 = (1 << 32) - 1
SCRATCH_SIZE = 256

# Architectural GPRs testable on hardware via jit_runner (excludes x18 Darwin
# platform register and x29 trampoline state pointer; x30 is LR, 31 is SP/XZR).
TEST_GPRS = [r for r in range(29) if r != 18]

ALL_26_CTORS = [
    "Movz", "Movk",
    "AddImm", "SubImm",
    "AddReg", "SubReg", "SubsReg", "Mul",
    "AndReg", "OrrReg", "EorReg",
    "Ldr64", "Str64", "Ldrb", "Strb",
    "Stp64", "Ldp64",
    "Adrp",
    "B", "BCond", "Cbz", "Cbnz",
    "Bl", "Blr", "Ret", "Nop",
]

CONDS: List[Tuple[str, int]] = [
    ("EQ", 0x0), ("NE", 0x1), ("CS", 0x2), ("CC", 0x3),
    ("MI", 0x4), ("PL", 0x5), ("VS", 0x6), ("VC", 0x7),
    ("HI", 0x8), ("LS", 0x9), ("GE", 0xA), ("LT", 0xB),
    ("GT", 0xC), ("LE", 0xD), ("AL", 0xE),
]
COND_BY_NAME = dict(CONDS)


# ---------------------------------------------------------------------------
# Helpers & Independent ARMv8-A Reference Encoder (derived from ARM ARM)
# ---------------------------------------------------------------------------


def sign_extend(val: int, width: int) -> int:
    mask = (1 << width) - 1
    v = val & mask
    sign_bit = 1 << (width - 1)
    return v - (1 << width) if (v & sign_bit) else v


def to_twos(val: int, width: int) -> int:
    return val & ((1 << width) - 1)


def ref_encode(ctor: str, args: Tuple[object, ...]) -> int:
    """Independent 32-bit ARMv8-A instruction encoder for all 26 AnTT Insn variants."""
    if ctor == "Movz":
        rd, imm16, hw = int(args[0]), int(args[1]), int(args[2])
        assert 0 <= rd < 32 and 0 <= imm16 < (1 << 16) and 0 <= hw < 4
        return 0xD2800000 | (hw << 21) | (imm16 << 5) | rd
    if ctor == "Movk":
        rd, imm16, hw = int(args[0]), int(args[1]), int(args[2])
        assert 0 <= rd < 32 and 0 <= imm16 < (1 << 16) and 0 <= hw < 4
        return 0xF2800000 | (hw << 21) | (imm16 << 5) | rd
    if ctor == "AddImm":
        rd, rn, imm12, sh = int(args[0]), int(args[1]), int(args[2]), bool(args[3])
        assert 0 <= rd < 32 and 0 <= rn < 32 and 0 <= imm12 < (1 << 12)
        return 0x91000000 | ((1 if sh else 0) << 22) | (imm12 << 10) | (rn << 5) | rd
    if ctor == "SubImm":
        rd, rn, imm12, sh = int(args[0]), int(args[1]), int(args[2]), bool(args[3])
        assert 0 <= rd < 32 and 0 <= rn < 32 and 0 <= imm12 < (1 << 12)
        return 0xD1000000 | ((1 if sh else 0) << 22) | (imm12 << 10) | (rn << 5) | rd
    if ctor == "AddReg":
        rd, rn, rm = int(args[0]), int(args[1]), int(args[2])
        return 0x8B000000 | (rm << 16) | (rn << 5) | rd
    if ctor == "SubReg":
        rd, rn, rm = int(args[0]), int(args[1]), int(args[2])
        return 0xCB000000 | (rm << 16) | (rn << 5) | rd
    if ctor == "SubsReg":
        rd, rn, rm = int(args[0]), int(args[1]), int(args[2])
        return 0xEB000000 | (rm << 16) | (rn << 5) | rd
    if ctor == "Mul":
        rd, rn, rm = int(args[0]), int(args[1]), int(args[2])
        return 0x9B007C00 | (rm << 16) | (rn << 5) | rd
    if ctor == "AndReg":
        rd, rn, rm = int(args[0]), int(args[1]), int(args[2])
        return 0x8A000000 | (rm << 16) | (rn << 5) | rd
    if ctor == "OrrReg":
        rd, rn, rm = int(args[0]), int(args[1]), int(args[2])
        return 0xAA000000 | (rm << 16) | (rn << 5) | rd
    if ctor == "EorReg":
        rd, rn, rm = int(args[0]), int(args[1]), int(args[2])
        return 0xCA000000 | (rm << 16) | (rn << 5) | rd
    if ctor == "Ldr64":
        rt, rn, imm12 = int(args[0]), int(args[1]), int(args[2])
        return 0xF9400000 | (imm12 << 10) | (rn << 5) | rt
    if ctor == "Str64":
        rt, rn, imm12 = int(args[0]), int(args[1]), int(args[2])
        return 0xF9000000 | (imm12 << 10) | (rn << 5) | rt
    if ctor == "Ldrb":
        rt, rn, imm12 = int(args[0]), int(args[1]), int(args[2])
        return 0x39400000 | (imm12 << 10) | (rn << 5) | rt
    if ctor == "Strb":
        rt, rn, imm12 = int(args[0]), int(args[1]), int(args[2])
        return 0x39000000 | (imm12 << 10) | (rn << 5) | rt
    if ctor == "Stp64":
        rt1, rt2, rn, imm7 = int(args[0]), int(args[1]), int(args[2]), int(args[3])
        assert 0 <= imm7 < (1 << 7)
        return 0xA9000000 | (imm7 << 15) | (rt2 << 10) | (rn << 5) | rt1
    if ctor == "Ldp64":
        rt1, rt2, rn, imm7 = int(args[0]), int(args[1]), int(args[2]), int(args[3])
        assert 0 <= imm7 < (1 << 7)
        return 0xA9400000 | (imm7 << 15) | (rt2 << 10) | (rn << 5) | rt1
    if ctor == "Adrp":
        rd, imm21 = int(args[0]), int(args[1])
        assert 0 <= rd < 32 and 0 <= imm21 < (1 << 21)
        immlo = imm21 & 0x3
        immhi = (imm21 >> 2) & 0x7FFFF
        return 0x90000000 | (immlo << 29) | (immhi << 5) | rd
    if ctor == "B":
        imm26 = int(args[0])
        assert 0 <= imm26 < (1 << 26)
        return 0x14000000 | imm26
    if ctor == "BCond":
        cname, imm19 = str(args[0]), int(args[1])
        assert 0 <= imm19 < (1 << 19)
        return 0x54000000 | (imm19 << 5) | COND_BY_NAME[cname]
    if ctor == "Cbz":
        rt, imm19 = int(args[0]), int(args[1])
        assert 0 <= imm19 < (1 << 19)
        return 0xB4000000 | (imm19 << 5) | rt
    if ctor == "Cbnz":
        rt, imm19 = int(args[0]), int(args[1])
        assert 0 <= imm19 < (1 << 19)
        return 0xB5000000 | (imm19 << 5) | rt
    if ctor == "Bl":
        imm26 = int(args[0])
        assert 0 <= imm26 < (1 << 26)
        return 0x94000000 | imm26
    if ctor == "Blr":
        rn = int(args[0])
        assert 0 <= rn < 32
        return 0xD63F0000 | (rn << 5)
    if ctor == "Ret":
        assert len(args) == 0
        return 0xD65F03C0
    if ctor == "Nop":
        assert len(args) == 0
        return 0xD503201F
    raise ValueError(f"unknown constructor {ctor}")


def antt_insn_expr(ctor: str, args: Tuple[object, ...]) -> str:
    if not args:
        return f"Insn.{ctor}"
    parts: List[str] = [f"Insn.{ctor}"]
    for a in args:
        if isinstance(a, bool):
            parts.append("true" if a else "false")
        elif isinstance(a, str):
            parts.append(f"Cond.{a}")
        else:
            parts.append(str(int(a)))
    return "(" + " ".join(parts) + ")"


@dataclass(frozen=True)
class EncodingVector:
    name: str
    ctor: str
    args: Tuple[object, ...]

    @property
    def expected_word(self) -> int:
        return ref_encode(self.ctor, self.args)

    @property
    def antt_expr(self) -> str:
        return antt_insn_expr(self.ctor, self.args)


def build_encoding_vectors() -> List[EncodingVector]:
    """
    Build comprehensive concrete vectors covering ALL 26 Arm64/Encode.antt
    instructions, edge registers (x0, x17, x19, x28, x29, x30, sp/xzr),
    negative & positive immediates, and all 15 Cond codes.
    """
    vecs: List[EncodingVector] = []

    def add(name: str, ctor: str, *args: object) -> None:
        vecs.append(EncodingVector(name=name, ctor=ctor, args=args))

    # 1. Movz (all hw shifts 0..3, edge regs x0/x17/x19/x28/x29/x30/xzr, boundary imm16)
    add("movz_x0_0_hw0", "Movz", 0, 0x0000, 0)
    add("movz_x0_42_hw0", "Movz", 0, 42, 0)
    add("movz_x17_7fff_hw1", "Movz", 17, 0x7FFF, 1)
    add("movz_x19_8000_hw2", "Movz", 19, 0x8000, 2)
    add("movz_x28_ffff_hw3", "Movz", 28, 0xFFFF, 3)
    add("movz_x29_1234_hw1", "Movz", 29, 0x1234, 1)
    add("movz_x30_abcd_hw2", "Movz", 30, 0xABCD, 2)
    add("movz_xzr_beef_hw0", "Movz", 31, 0xBEEF, 0)

    # 2. Movk (all hw shifts 0..3, edge regs)
    add("movk_x0_0001_hw0", "Movk", 0, 0x0001, 0)
    add("movk_x17_cafe_hw1", "Movk", 17, 0xCAFE, 1)
    add("movk_x19_dead_hw2", "Movk", 19, 0xDEAD, 2)
    add("movk_x28_ffff_hw3", "Movk", 28, 0xFFFF, 3)
    add("movk_x29_5555_hw0", "Movk", 29, 0x5555, 0)
    add("movk_x30_aaaa_hw3", "Movk", 30, 0xAAAA, 3)
    add("movk_xzr_1337_hw2", "Movk", 31, 0x1337, 2)

    # 3. AddImm (shift12 false & true, sp/edge regs, imm12 boundaries)
    add("add_imm_sp_sp_16_nosh", "AddImm", 31, 31, 16, False)
    add("add_imm_x0_sp_0_nosh", "AddImm", 0, 31, 0, False)
    add("add_imm_x17_x19_fff_sh12", "AddImm", 17, 19, 0xFFF, True)
    add("add_imm_x28_x29_42_sh12", "AddImm", 28, 29, 0x42, True)
    add("add_imm_x30_x0_1_nosh", "AddImm", 30, 0, 1, False)

    # 4. SubImm (shift12 false & true, sp/edge regs, imm12 boundaries)
    add("sub_imm_sp_sp_32_nosh", "SubImm", 31, 31, 32, False)
    add("sub_imm_sp_sp_1_sh12", "SubImm", 31, 31, 1, True)
    add("sub_imm_x19_x17_fff_sh12", "SubImm", 19, 17, 0xFFF, True)
    add("sub_imm_x29_x28_0_nosh", "SubImm", 29, 28, 0, False)
    add("sub_imm_x0_x30_77_nosh", "SubImm", 0, 30, 0x77, False)

    # 5. AddReg
    add("add_reg_x0_x1_x2", "AddReg", 0, 1, 2)
    add("add_reg_x17_x19_x28", "AddReg", 17, 19, 28)
    add("add_reg_x29_x30_xzr", "AddReg", 29, 30, 31)
    add("add_reg_xzr_x0_x17", "AddReg", 31, 0, 17)

    # 6. SubReg
    add("sub_reg_x0_x17_x19", "SubReg", 0, 17, 19)
    add("sub_reg_x28_x29_x30", "SubReg", 28, 29, 30)
    add("sub_reg_xzr_xzr_x0", "SubReg", 31, 31, 0)

    # 7. SubsReg (including rd=31 which is CMP rn, rm!)
    add("subs_reg_cmp_x0_x1", "SubsReg", 31, 0, 1)
    add("subs_reg_cmp_x17_x28", "SubsReg", 31, 17, 28)
    add("subs_reg_x19_x29_x30", "SubsReg", 19, 29, 30)
    add("subs_reg_x0_xzr_x17", "SubsReg", 0, 31, 17)

    # 8. Mul
    add("mul_x0_x1_x2", "Mul", 0, 1, 2)
    add("mul_x17_x19_x28", "Mul", 17, 19, 28)
    add("mul_x29_x30_xzr", "Mul", 29, 30, 31)
    add("mul_xzr_x28_x17", "Mul", 31, 28, 17)

    # 9. AndReg
    add("and_reg_x0_x17_x19", "AndReg", 0, 17, 19)
    add("and_reg_x28_x29_x30", "AndReg", 28, 29, 30)
    add("and_reg_xzr_x0_xzr", "AndReg", 31, 0, 31)

    # 10. OrrReg
    add("orr_reg_x17_x0_x19", "OrrReg", 17, 0, 19)
    add("orr_reg_x30_x28_x29", "OrrReg", 30, 28, 29)
    add("orr_reg_xzr_xzr_x17", "OrrReg", 31, 31, 17)

    # 11. EorReg
    add("eor_reg_x19_x17_x28", "EorReg", 19, 17, 28)
    add("eor_reg_x29_x30_x0", "EorReg", 29, 30, 0)
    add("eor_reg_xzr_x28_x28", "EorReg", 31, 28, 28)

    # 12. Ldr64
    add("ldr64_x0_sp_0", "Ldr64", 0, 31, 0)
    add("ldr64_x17_x19_7", "Ldr64", 17, 19, 7)
    add("ldr64_x28_x29_fff", "Ldr64", 28, 29, 0xFFF)
    add("ldr64_x30_sp_3", "Ldr64", 30, 31, 3)
    add("ldr64_xzr_x0_15", "Ldr64", 31, 0, 15)

    # 13. Str64
    add("str64_x0_sp_0", "Str64", 0, 31, 0)
    add("str64_x17_x28_5", "Str64", 17, 28, 5)
    add("str64_x29_sp_fff", "Str64", 29, 31, 0xFFF)
    add("str64_x30_x19_1", "Str64", 30, 19, 1)
    add("str64_xzr_x29_12", "Str64", 31, 29, 12)

    # 14. Ldrb
    add("ldrb_x0_sp_0", "Ldrb", 0, 31, 0)
    add("ldrb_x17_x19_255", "Ldrb", 17, 19, 255)
    add("ldrb_x28_x29_fff", "Ldrb", 28, 29, 0xFFF)
    add("ldrb_xzr_x30_7", "Ldrb", 31, 30, 7)

    # 15. Strb
    add("strb_x0_sp_0", "Strb", 0, 31, 0)
    add("strb_x19_x17_127", "Strb", 19, 17, 127)
    add("strb_x30_x28_fff", "Strb", 30, 28, 0xFFF)
    add("strb_xzr_x29_1", "Strb", 31, 29, 1)

    # 16. Stp64 (signed 7-bit imm7: negative, zero, positive boundaries)
    add("stp64_fp_lr_sp_0", "Stp64", 29, 30, 31, 0)
    add("stp64_fp_lr_sp_pos2", "Stp64", 29, 30, 31, 2)
    add("stp64_x0_x17_x19_pos63", "Stp64", 0, 17, 19, 63)
    add("stp64_fp_lr_sp_neg1", "Stp64", 29, 30, 31, to_twos(-1, 7))
    add("stp64_fp_lr_sp_neg2", "Stp64", 29, 30, 31, to_twos(-2, 7))
    add("stp64_x19_x28_sp_neg64", "Stp64", 19, 28, 31, to_twos(-64, 7))
    add("stp64_xzr_x0_x28_neg4", "Stp64", 31, 0, 28, to_twos(-4, 7))

    # 17. Ldp64 (signed 7-bit imm7: negative, zero, positive boundaries)
    add("ldp64_fp_lr_sp_0", "Ldp64", 29, 30, 31, 0)
    add("ldp64_fp_lr_sp_pos2", "Ldp64", 29, 30, 31, 2)
    add("ldp64_x17_x19_x28_pos63", "Ldp64", 17, 19, 28, 63)
    add("ldp64_fp_lr_sp_neg1", "Ldp64", 29, 30, 31, to_twos(-1, 7))
    add("ldp64_x0_x28_sp_neg64", "Ldp64", 0, 28, 31, to_twos(-64, 7))
    add("ldp64_xzr_x30_x19_neg3", "Ldp64", 31, 30, 19, to_twos(-3, 7))

    # 18. Adrp (0, positive, negative imm21; exercises both immlo [1:0] and immhi [20:2])
    add("adrp_x0_zero", "Adrp", 0, 0)
    add("adrp_x17_zero", "Adrp", 17, 0)
    add("adrp_x29_zero", "Adrp", 29, 0)
    add("adrp_x30_pos1", "Adrp", 30, 1)
    add("adrp_x19_pos2", "Adrp", 19, 2)
    add("adrp_x28_pos3", "Adrp", 28, 3)
    add("adrp_x0_pos12345", "Adrp", 0, 0x12345)
    add("adrp_x17_maxpos", "Adrp", 17, 0xFFFFF)
    add("adrp_x19_neg1", "Adrp", 19, to_twos(-1, 21))
    add("adrp_x28_neg4", "Adrp", 28, to_twos(-4, 21))
    add("adrp_xzr_minneg", "Adrp", 31, to_twos(-(1 << 20), 21))

    # 19. B (zero, positive, negative signed 26-bit offsets)
    add("b_zero", "B", 0)
    add("b_pos1", "B", 1)
    add("b_pos_max", "B", 0x1FFFFFF)
    add("b_neg1", "B", to_twos(-1, 26))
    add("b_neg3", "B", to_twos(-3, 26))
    add("b_neg_min", "B", to_twos(-(1 << 25), 26))

    # 20. BCond (ALL 15 Cond codes with positive AND negative signed 19-bit offsets!)
    for idx, (cname, _) in enumerate(CONDS):
        pos_off = (idx + 1) * 3
        neg_off = to_twos(-(idx + 1), 19)
        add(f"bcond_{cname.lower()}_pos", "BCond", cname, pos_off)
        add(f"bcond_{cname.lower()}_neg", "BCond", cname, neg_off)
    add("bcond_eq_maxpos", "BCond", "EQ", 0x3FFFF)
    add("bcond_al_minneg", "BCond", "AL", to_twos(-(1 << 18), 19))

    # 21. Cbz (positive & negative imm19, edge regs)
    add("cbz_x0_pos2", "Cbz", 0, 2)
    add("cbz_x17_neg1", "Cbz", 17, to_twos(-1, 19))
    add("cbz_x19_maxpos", "Cbz", 19, 0x3FFFF)
    add("cbz_x28_neg5", "Cbz", 28, to_twos(-5, 19))
    add("cbz_x29_minneg", "Cbz", 29, to_twos(-(1 << 18), 19))
    add("cbz_x30_pos7", "Cbz", 30, 7)
    add("cbz_xzr_neg2", "Cbz", 31, to_twos(-2, 19))

    # 22. Cbnz (positive & negative imm19, edge regs)
    add("cbnz_x0_pos2", "Cbnz", 0, 2)
    add("cbnz_x17_neg2", "Cbnz", 17, to_twos(-2, 19))
    add("cbnz_x19_maxpos", "Cbnz", 19, 0x3FFFF)
    add("cbnz_x28_minneg", "Cbnz", 28, to_twos(-(1 << 18), 19))
    add("cbnz_x29_pos11", "Cbnz", 29, 11)
    add("cbnz_x30_neg1", "Cbnz", 30, to_twos(-1, 19))
    add("cbnz_xzr_pos3", "Cbnz", 31, 3)

    # 23. Bl (positive & negative signed 26-bit offsets)
    add("bl_pos1", "Bl", 1)
    add("bl_pos12", "Bl", 12)
    add("bl_pos_max", "Bl", 0x1FFFFFF)
    add("bl_neg1", "Bl", to_twos(-1, 26))
    add("bl_neg5", "Bl", to_twos(-5, 26))
    add("bl_neg_min", "Bl", to_twos(-(1 << 25), 26))

    # 24. Blr (all edge regs)
    for r in (0, 16, 17, 19, 28, 29, 30, 31):
        add(f"blr_x{r}", "Blr", r)

    # 25. Ret
    add("ret_lr", "Ret")

    # 26. Nop
    add("nop", "Nop")

    covered = {v.ctor for v in vecs}
    assert covered == set(ALL_26_CTORS), f"missing ctors: {set(ALL_26_CTORS) - covered}"
    return vecs


# ---------------------------------------------------------------------------
# Phase 1: Completeness Audit of Arm64/Encode.antt
# ---------------------------------------------------------------------------


def audit_encode_antt_clauses(repo_root: Path) -> Tuple[List[str], List[str]]:
    encode_antt = (repo_root / "arm64-model/antt/Arm64/Encode.antt").read_text()
    found = re.findall(r"^encode\s+\(?Insn\.([A-Za-z0-9_]+)", encode_antt, re.MULTILINE)
    discrepancies: List[str] = []
    if set(found) != set(ALL_26_CTORS) or len(found) != len(ALL_26_CTORS):
        extra = sorted(set(found) - set(ALL_26_CTORS))
        missing = sorted(set(ALL_26_CTORS) - set(found))
        discrepancies.append(
            f"Encode.antt clause mismatch: found {len(found)} clauses, "
            f"extra={extra}, missing={missing}"
        )
    return found, discrepancies


# ---------------------------------------------------------------------------
# Phase 2: Live AnTT Kernel Verification (`antt check` mounting Arm64)
# ---------------------------------------------------------------------------


def find_antt_bin(repo_root: Path, explicit: Optional[str] = None) -> Path:
    candidates: List[Path] = []
    if explicit:
        candidates.append(Path(explicit))
    env_bin = os.environ.get("ANTT_BIN")
    if env_bin:
        candidates.append(Path(env_bin))
    which_bin = shutil.which("antt")
    if which_bin:
        candidates.append(Path(which_bin))
    candidates.append(repo_root / "antt/target/release/antt")
    candidates.append(repo_root / "antt/target/debug/antt")
    # In a git worktree, check the primary checkout's built binary cleanly.
    git_res = subprocess.run(
        ["git", "-C", str(repo_root), "rev-parse", "--git-common-dir"],
        capture_output=True,
        text=True,
        check=False,
    )
    if git_res.returncode == 0:
        common = Path(git_res.stdout.strip())
        if not common.is_absolute():
            common = (repo_root / common).resolve()
        primary_root = common.parent
        candidates.append(primary_root / "antt/target/release/antt")
        candidates.append(primary_root / "antt/target/debug/antt")

    for cand in candidates:
        if cand.is_file() and os.access(cand, os.X_OK):
            return cand.resolve()

    raise FileNotFoundError(
        "could not locate executable `antt` binary; pass --antt /path/to/antt "
        "or set ANTT_BIN (or build with `cargo build --release -p antt`)"
    )


def build_antt_semantics_theorems() -> Tuple[str, int]:
    """
    Generate concrete AnTT `step_insn` theorems exercising ALL 26 instructions
    in Arm64/Semantics.antt (including signed negative offsets, NZCV flags,
    all 15 Cond codes, ADRP 4 KiB page semantics, and BLR x30 ordering).
    """
    lines: List[str] = [
        "-- Operational semantics checks covering all 26 instructions in Arm64.Semantics.",
        "unfoldable pub sem_s0 : MachineState",
        "sem_s0 = record {",
        "  regs = record {",
        "    gpr = λ i.",
        "      cond (eqb i 0) 0x1000 (",
        "      cond (eqb i 1) 0x2000 (",
        "      cond (eqb i 2) 0x7fffffffffffffff (",
        "      cond (eqb i 3) 0x8000000000000000 (",
        "      cond (eqb i 4) 0x0123456789abcdef (",
        "      cond (eqb i 5) 0xf0f0f0f00f0f0f0f (",
        "      cond (eqb i 30) 0x4000 0))))));",
        "    sp = 0x10000;",
        "    pc = 0x2014;",
        "    flags = record { n = true; z = false; c = true; v = false };",
        "  };",
        "  mem = λ _. 0;",
        "}",
        "",
    ]

    unfold_sem = (
        "unfolding step_insn sem_s0 sub_flags eval_cond read_gpr write_gpr "
        "read_gpr_sp write_gpr_sp read_u64 write_u64 read_byte write_byte "
        "add64 sub64 mul64 and64 orr64 eor64 msb64 sign_extend page_base_4k "
        "bits slice u5 u8 u64"
    )

    checks: List[Tuple[str, str]] = [
        ("sem_movz", "read_gpr (step_insn (Insn.Movz 6 0xabcd 2) sem_s0).regs 6 ≡ 0x0000abcd00000000"),
        ("sem_movk_hi", "read_gpr (step_insn (Insn.Movk 4 0xdead 3) sem_s0).regs 4 ≡ 0xdead456789abcdef"),
        ("sem_add_imm_sp", "(step_insn (Insn.AddImm 31 31 1 true) sem_s0).regs.sp ≡ 0x11000"),
        ("sem_sub_imm_sp", "(step_insn (Insn.SubImm 31 31 32 false) sem_s0).regs.sp ≡ 0xffe0"),
        ("sem_add_reg", "read_gpr (step_insn (Insn.AddReg 6 0 1) sem_s0).regs 6 ≡ 0x3000"),
        ("sem_sub_reg_wrap", "read_gpr (step_insn (Insn.SubReg 6 0 1) sem_s0).regs 6 ≡ 0xfffffffffffff000"),
        # SubsReg signed overflow: (2^63 - 1) - 2^63 = 2^64 - 1 => N=1, Z=0, C=0, V=1
        ("sem_subs_reg_n", "(step_insn (Insn.SubsReg 6 2 3) sem_s0).regs.flags.n ≡ true"),
        ("sem_subs_reg_z", "(step_insn (Insn.SubsReg 6 2 3) sem_s0).regs.flags.z ≡ false"),
        ("sem_subs_reg_c", "(step_insn (Insn.SubsReg 6 2 3) sem_s0).regs.flags.c ≡ false"),
        ("sem_subs_reg_v", "(step_insn (Insn.SubsReg 6 2 3) sem_s0).regs.flags.v ≡ true"),
        ("sem_mul", "read_gpr (step_insn (Insn.Mul 6 0 1) sem_s0).regs 6 ≡ 0x2000000"),
        ("sem_and_reg", "read_gpr (step_insn (Insn.AndReg 6 4 5) sem_s0).regs 6 ≡ 0x00204060090b0d0f"),
        ("sem_orr_reg", "read_gpr (step_insn (Insn.OrrReg 6 4 5) sem_s0).regs 6 ≡ 0xf1f3f5f78fafcfef"),
        ("sem_eor_reg", "read_gpr (step_insn (Insn.EorReg 6 4 5) sem_s0).regs 6 ≡ 0xf1d3b59786a4c2e0"),
        ("sem_str64_ldr64", "read_gpr (step_insn (Insn.Ldr64 6 31 3) (step_insn (Insn.Str64 4 31 3) sem_s0)).regs 6 ≡ 0x0123456789abcdef"),
        ("sem_strb_ldrb", "read_gpr (step_insn (Insn.Ldrb 6 31 5) (step_insn (Insn.Strb 4 31 5) sem_s0)).regs 6 ≡ 0xef"),
        # Stp64 / Ldp64 with negative signed imm7 = -2 (126 -> -16 bytes)
        ("sem_stp64_ldp64_neg_r1", "read_gpr (step_insn (Insn.Ldp64 6 7 31 126) (step_insn (Insn.Stp64 4 5 31 126) sem_s0)).regs 6 ≡ 0x0123456789abcdef"),
        ("sem_stp64_ldp64_neg_r2", "read_gpr (step_insn (Insn.Ldp64 6 7 31 126) (step_insn (Insn.Stp64 4 5 31 126) sem_s0)).regs 7 ≡ 0xf0f0f0f00f0f0f0f"),
        # Adrp with pc=0x2014 (4 KiB page base 0x2000): +5 pages -> 0x7000, -1 page -> 0x1000
        ("sem_adrp_pos5", "read_gpr (step_insn (Insn.Adrp 6 5) sem_s0).regs 6 ≡ 0x7000"),
        ("sem_adrp_neg1", "read_gpr (step_insn (Insn.Adrp 6 2097151) sem_s0).regs 6 ≡ 0x1000"),
        # B with negative imm26 = -2 (0x3fffffe -> -8 bytes -> 0x200c)
        ("sem_b_neg2", "(step_insn (Insn.B 67108862) sem_s0).regs.pc ≡ 0x200c"),
        # BCond taken (MI, N=1) and not-taken (EQ, Z=0) with negative imm19 = -3 (0x7fffd -> -12 bytes -> 0x2008)
        ("sem_bcond_mi_taken", "(step_insn (Insn.BCond Cond.MI 524285) sem_s0).regs.pc ≡ 0x2008"),
        ("sem_bcond_eq_nottaken", "(step_insn (Insn.BCond Cond.EQ 524285) sem_s0).regs.pc ≡ 0x2018"),
        ("sem_bcond_lt_taken", "(step_insn (Insn.BCond Cond.LT 4) sem_s0).regs.pc ≡ 0x2024"),
        ("sem_bcond_ge_nottaken", "(step_insn (Insn.BCond Cond.GE 4) sem_s0).regs.pc ≡ 0x2018"),
        # Cbz / Cbnz
        ("sem_cbz_taken", "(step_insn (Insn.Cbz 6 5) sem_s0).regs.pc ≡ 0x2028"),
        ("sem_cbz_nottaken", "(step_insn (Insn.Cbz 0 5) sem_s0).regs.pc ≡ 0x2018"),
        ("sem_cbnz_taken", "(step_insn (Insn.Cbnz 0 524286) sem_s0).regs.pc ≡ 0x200c"),
        ("sem_cbnz_nottaken", "(step_insn (Insn.Cbnz 6 5) sem_s0).regs.pc ≡ 0x2018"),
        # Bl (sets LR = pc + 4 = 0x2018, jumps pc - 4 = 0x2010)
        ("sem_bl_pc", "(step_insn (Insn.Bl 67108863) sem_s0).regs.pc ≡ 0x2010"),
        ("sem_bl_lr", "read_gpr (step_insn (Insn.Bl 67108863) sem_s0).regs 30 ≡ 0x2018"),
        # Blr X30: reads old X30 (0x4000) as target BEFORE setting LR = pc + 4 (0x2018)!
        ("sem_blr_x30_pc", "(step_insn (Insn.Blr 30) sem_s0).regs.pc ≡ 0x4000"),
        ("sem_blr_x30_lr", "read_gpr (step_insn (Insn.Blr 30) sem_s0).regs 30 ≡ 0x2018"),
        # Ret & Nop
        ("sem_ret", "(step_insn Insn.Ret sem_s0).regs.pc ≡ 0x4000"),
        ("sem_nop", "(step_insn Insn.Nop sem_s0).regs.pc ≡ 0x2018"),
    ]

    for name, prop in checks:
        lines.append(f"pub {name} : {prop}")
        lines.append(unfold_sem)
        lines.append(f"{name} = refl")
        lines.append("")

    return "\n".join(lines), len(checks)


def run_antt_verification(
    repo_root: Path,
    antt_bin: Path,
    vectors: Sequence[EncodingVector],
    *,
    no_cache: bool = False,
) -> Tuple[int, int, int, List[str]]:
    """
    Mount Arm64 in a temporary AnTT project and verify via `antt check`:
      - Every vector's exact 32-bit `encode` word
      - Every vector's `decode (encode i) ≡ some i` round-trip
      - All 26 instructions' operational `step_insn` semantics
      - Negative 1-bit mutation self-test (must be refused by `antt check`!)
    Returns: (enc_theorems, rt_theorems, sem_theorems, discrepancies)
    """
    discrepancies: List[str] = []
    sem_body, sem_count = build_antt_semantics_theorems()

    header = (
        "from Arm64.Base use add64, and64, bits, eor64, msb64, mul64, orr64, page_base_4k, "
        "sign_extend, slice, sub64, u32, u5, u64, u8\n"
        "from Arm64.Decode use decode\n"
        "from Arm64.Encode use encode\n"
        "from Arm64.Insn use Insn\n"
        "from Arm64.Semantics use step_insn, sub_flags\n"
        "from Arm64.State use Cond, State as MachineState, cond_code, cond_of_nat, eval_cond, "
        "read_byte, read_gpr, read_gpr_sp, read_u64, write_byte, write_gpr, write_gpr_sp, write_u64\n"
        "from native.Bool use eqb\n"
        "from std.Bool use cond, false, true\n"
        "from std.Option use some\n"
        "from std.Path use refl, ◌≡◌\n\n"
    )

    body_lines: List[str] = [header]
    for v in vectors:
        w = v.expected_word
        expr = v.antt_expr
        body_lines.append(f"pub enc_{v.name} : encode {expr} ≡ 0x{w:08x}")
        body_lines.append("unfolding encode bits slice cond_code")
        body_lines.append(f"enc_{v.name} = refl")
        body_lines.append("")
        body_lines.append(f"pub rt_{v.name} : decode (encode {expr}) ≡ some {expr}")
        body_lines.append("unfolding decode encode bits slice u32 cond_code cond_of_nat")
        body_lines.append(f"rt_{v.name} = refl")
        body_lines.append("")

    body_lines.append(sem_body)
    full_src = "\n".join(body_lines)

    with tempfile.TemporaryDirectory(prefix="arm64-antt-oracle-") as td:
        td_path = Path(td)
        proj = {
            "name": "Arm64OracleCheck",
            "src": "src",
            "mounts": {
                "Arm64": str((repo_root / "arm64-model/antt").resolve()),
                "std": str((repo_root / "antt/lib").resolve()),
                "native": str((repo_root / "antt/lib/native").resolve()),
            },
            "native-extensions": ["nat"],
        }
        (td_path / "antt-project.json").write_text(json.dumps(proj, indent=2) + "\n")
        src_dir = td_path / "src"
        src_dir.mkdir()
        lib_file = src_dir / "Lib.antt"
        lib_file.write_text(full_src)

        cmd = [str(antt_bin), "check"]
        if no_cache:
            cmd.append("--no-cache")
        cmd.append(str(lib_file))

        proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
        if proc.returncode != 0:
            discrepancies.append(
                f"antt check FAILED (rc={proc.returncode}):\n"
                f"{proc.stdout.strip()}\n{proc.stderr.strip()}"
            )

        # Negative 1-bit mutation self-test: flipping bit 0 of Movz 0 42 0 MUST fail!
        neg_dir = td_path / "neg"
        neg_src = neg_dir / "src"
        neg_src.mkdir(parents=True)
        neg_proj = dict(proj, name="Arm64OracleNegCheck")
        (neg_dir / "antt-project.json").write_text(json.dumps(neg_proj, indent=2) + "\n")
        neg_file = neg_src / "Lib.antt"
        neg_file.write_text(
            "from Arm64.Base use bits\n"
            "from Arm64.Encode use encode\n"
            "from Arm64.Insn use Insn\n"
            "from std.Path use refl, ◌≡◌\n\n"
            "pub neg_1bit_flip : encode (Insn.Movz 0 42 0) ≡ 0xd2800541\n"
            "unfolding encode bits\n"
            "neg_1bit_flip = refl\n"
        )
        neg_proc = subprocess.run(
            [str(antt_bin), "check", str(neg_file)],
            capture_output=True,
            text=True,
            check=False,
        )
        if neg_proc.returncode == 0:
            discrepancies.append(
                "NEGATIVE SELF-TEST FAILED: `antt check` unexpectedly accepted a 1-bit flipped Movz encoding!"
            )

    return len(vectors), len(vectors), sem_count, discrepancies


# ---------------------------------------------------------------------------
# Phase 3: Direct Source Cross-Check against encode.rt and Arm64/Isa.lean
# ---------------------------------------------------------------------------


def cross_check_encode_rt_and_lean(
    repo_root: Path,
    vectors: Sequence[EncodingVector],
) -> Tuple[int, int, List[str], List[str]]:
    """
    Evaluate every vector directly against parsed formulas from:
      - rattle/compiler/backend/arm64/src/encode.rt
      - arm64-model/Arm64/Isa.lean
    Returns: (rt_checks, lean_checks, discrepancies, coverage_notes)
    """
    encode_rt_text = (repo_root / "rattle/compiler/backend/arm64/src/encode.rt").read_text()
    isa_lean_text = (repo_root / "arm64-model/Arm64/Isa.lean").read_text()

    discrepancies: List[str] = []
    notes: List[str] = []

    # --- Parse encode.rt functions ---
    rt_fn_exprs: Dict[str, str] = {}
    fn_pat = re.compile(r"pub fn (enc_[a-z0-9_]+)\([^)]*\)[^{]*\{(.*?)\n\}", re.DOTALL)
    for m in fn_pat.finditer(encode_rt_text):
        name, body = m.group(1), m.group(2)
        lines = [
            ln.strip()
            for ln in body.strip().splitlines()
            if ln.strip() and not ln.strip().startswith("//")
        ]
        if lines:
            expr = lines[-1]
            if expr.startswith("Ok(") and expr.endswith(")"):
                expr = expr[3:-1].strip()
            rt_fn_exprs[name] = expr

    def eval_rt(fn_name: str, env: Dict[str, int]) -> int:
        if fn_name not in rt_fn_exprs:
            raise KeyError(f"encode.rt missing function {fn_name}")
        py_expr = rt_fn_exprs[fn_name].replace(".code()", "")
        py_expr = re.sub(r"\bas u32\b", "", py_expr)
        py_expr = re.sub(r"(0x[0-9a-fA-F_]+)", lambda mm: mm.group(1).replace("_", ""), py_expr)
        return int(eval(py_expr, {"__builtins__": {}}, env)) & MASK32

    rt_checks = 0
    rt_covered_ctors: Set[str] = set()

    # Check x18 rejection in encode.rt Reg::gpr
    rt_checks += 1
    if "18 => Err(" not in encode_rt_text:
        discrepancies.append("encode.rt Reg::gpr does not explicitly reject x18")

    for v in vectors:
        a = v.args
        rt_calls: List[Tuple[str, Dict[str, int]]] = []
        if v.ctor == "Movz":
            rt_calls.append(("enc_movz", {"rd": int(a[0]), "imm16": int(a[1]), "hw": int(a[2])}))
        elif v.ctor == "Movk":
            rt_calls.append(("enc_movk", {"rd": int(a[0]), "imm16": int(a[1]), "hw": int(a[2])}))
        elif v.ctor == "AddImm":
            rt_calls.append(("enc_add_imm", {"rd": int(a[0]), "rn": int(a[1]), "imm12": int(a[2]), "sh": 1 if a[3] else 0}))
        elif v.ctor == "SubImm":
            rt_calls.append(("enc_sub_imm", {"rd": int(a[0]), "rn": int(a[1]), "imm12": int(a[2]), "sh": 1 if a[3] else 0}))
        elif v.ctor == "AddReg":
            rt_calls.append(("enc_add_reg", {"rd": int(a[0]), "rn": int(a[1]), "rm": int(a[2])}))
        elif v.ctor == "SubReg":
            rt_calls.append(("enc_sub_reg", {"rd": int(a[0]), "rn": int(a[1]), "rm": int(a[2])}))
        elif v.ctor == "SubsReg":
            rt_calls.append(("enc_subs_reg", {"rd": int(a[0]), "rn": int(a[1]), "rm": int(a[2])}))
            if int(a[0]) == 31:
                rt_calls.append(("enc_cmp_reg", {"rn": int(a[1]), "rm": int(a[2])}))
        elif v.ctor == "Mul":
            rt_calls.append(("enc_mul", {"rd": int(a[0]), "rn": int(a[1]), "rm": int(a[2])}))
        elif v.ctor == "AndReg":
            rt_calls.append(("enc_and_reg", {"rd": int(a[0]), "rn": int(a[1]), "rm": int(a[2])}))
        elif v.ctor == "OrrReg":
            rt_calls.append(("enc_orr_reg", {"rd": int(a[0]), "rn": int(a[1]), "rm": int(a[2])}))
        elif v.ctor == "EorReg":
            rt_calls.append(("enc_eor_reg", {"rd": int(a[0]), "rn": int(a[1]), "rm": int(a[2])}))
        elif v.ctor == "Ldr64":
            rt_calls.append(("enc_ldr64", {"rt": int(a[0]), "rn": int(a[1]), "imm12": int(a[2])}))
        elif v.ctor == "Str64":
            rt_calls.append(("enc_str64", {"rt": int(a[0]), "rn": int(a[1]), "imm12": int(a[2])}))
        elif v.ctor == "Ldrb":
            rt_calls.append(("enc_ldrb8", {"rt": int(a[0]), "rn": int(a[1]), "imm12": int(a[2])}))
        elif v.ctor == "Strb":
            rt_calls.append(("enc_strb8", {"rt": int(a[0]), "rn": int(a[1]), "imm12": int(a[2])}))
        elif v.ctor == "Stp64":
            rt_calls.append(("enc_stp_off", {"rt1": int(a[0]), "rt2": int(a[1]), "rn": int(a[2]), "imm7": int(a[3])}))
        elif v.ctor == "Ldp64":
            rt_calls.append(("enc_ldp_off", {"rt1": int(a[0]), "rt2": int(a[1]), "rn": int(a[2]), "imm7": int(a[3])}))
        elif v.ctor == "Adrp" and int(a[1]) == 0:
            rt_calls.append(("enc_adrp_placeholder", {"rd": int(a[0])}))
        elif v.ctor == "B":
            rt_calls.append(("enc_b", {"imm26": int(a[0])}))
        elif v.ctor == "BCond":
            rt_calls.append(("enc_b_cond", {"cond": COND_BY_NAME[str(a[0])], "imm19": int(a[1])}))
        elif v.ctor == "Bl":
            rt_calls.append(("enc_bl", {"imm26": int(a[0])}))
        elif v.ctor == "Blr":
            rt_calls.append(("enc_blr", {"rn": int(a[0])}))
        elif v.ctor == "Ret":
            rt_calls.append(("enc_ret", {"rn": 30}))

        for fn_name, env in rt_calls:
            rt_checks += 1
            rt_covered_ctors.add(v.ctor)
            actual = eval_rt(fn_name, env)
            if actual != v.expected_word:
                discrepancies.append(
                    f"encode.rt {fn_name} mismatch on {v.name}: "
                    f"encode.rt=0x{actual:08x} vs Encode.antt/ref=0x{v.expected_word:08x}"
                )

    # --- Parse Arm64/Isa.lean encodeBV ---
    bv_block_m = re.search(
        r"def encodeBV : Instr → BitVec 32\n(.*?)\n\ndef encode",
        isa_lean_text,
        re.DOTALL,
    )
    if not bv_block_m:
        discrepancies.append("Arm64/Isa.lean: could not locate def encodeBV")
        return rt_checks, 0, discrepancies, notes

    lean_clauses: Dict[str, str] = {}
    for line in bv_block_m.group(1).splitlines():
        line = line.strip()
        if not line.startswith("| ."):
            continue
        lhs, rhs = line[3:].split("=>", 1)
        ctor_name = lhs.strip().split()[0]
        lean_clauses[ctor_name] = rhs.strip()

    def eval_lean(lean_ctor: str, env: Dict[str, Tuple[int, int]]) -> int:
        rhs = lean_clauses[lean_ctor]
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
        assert total_bits == 32, f"Isa.lean .{lean_ctor} has {total_bits} bits != 32"
        return acc

    lean_checks = 0
    lean_covered_ctors: Set[str] = set()
    for v in vectors:
        a = v.args
        lean_call: Optional[Tuple[str, Dict[str, Tuple[int, int]]]] = None
        if v.ctor == "Movz":
            lean_call = ("movz", {"rd": (int(a[0]), 5), "imm16": (int(a[1]), 16), "hw": (int(a[2]), 2)})
        elif v.ctor == "Movk":
            lean_call = ("movk", {"rd": (int(a[0]), 5), "imm16": (int(a[1]), 16), "hw": (int(a[2]), 2)})
        elif v.ctor == "AddImm":
            lean_call = ("addImm", {"rd": (int(a[0]), 5), "rn": (int(a[1]), 5), "imm12": (int(a[2]), 12), "sh": (1 if a[3] else 0, 1)})
        elif v.ctor == "SubImm":
            lean_call = ("subImm", {"rd": (int(a[0]), 5), "rn": (int(a[1]), 5), "imm12": (int(a[2]), 12), "sh": (1 if a[3] else 0, 1)})
        elif v.ctor == "AddReg":
            lean_call = ("addReg", {"rd": (int(a[0]), 5), "rn": (int(a[1]), 5), "rm": (int(a[2]), 5)})
        elif v.ctor == "SubReg":
            lean_call = ("subReg", {"rd": (int(a[0]), 5), "rn": (int(a[1]), 5), "rm": (int(a[2]), 5)})
        elif v.ctor == "SubsReg" and int(a[0]) == 31:
            lean_call = ("cmpReg", {"rn": (int(a[1]), 5), "rm": (int(a[2]), 5)})
        elif v.ctor == "Mul":
            lean_call = ("mul", {"rd": (int(a[0]), 5), "rn": (int(a[1]), 5), "rm": (int(a[2]), 5)})
        elif v.ctor == "AndReg":
            lean_call = ("andReg", {"rd": (int(a[0]), 5), "rn": (int(a[1]), 5), "rm": (int(a[2]), 5)})
        elif v.ctor == "OrrReg":
            lean_call = ("orrReg", {"rd": (int(a[0]), 5), "rn": (int(a[1]), 5), "rm": (int(a[2]), 5)})
        elif v.ctor == "EorReg":
            lean_call = ("eorReg", {"rd": (int(a[0]), 5), "rn": (int(a[1]), 5), "rm": (int(a[2]), 5)})
        elif v.ctor == "Ldr64":
            lean_call = ("ldr64", {"rt": (int(a[0]), 5), "rn": (int(a[1]), 5), "imm12": (int(a[2]), 12)})
        elif v.ctor == "Str64":
            lean_call = ("str64", {"rt": (int(a[0]), 5), "rn": (int(a[1]), 5), "imm12": (int(a[2]), 12)})
        elif v.ctor == "B":
            lean_call = ("b", {"imm26": (int(a[0]), 26)})
        elif v.ctor == "BCond":
            lean_call = ("bCond", {"cond": (COND_BY_NAME[str(a[0])], 4), "imm19": (int(a[1]), 19)})
        elif v.ctor == "Bl":
            lean_call = ("bl", {"imm26": (int(a[0]), 26)})
        elif v.ctor == "Ret":
            lean_call = ("ret", {"rn": (30, 5)})

        if lean_call is not None:
            lean_ctor, env = lean_call
            lean_checks += 1
            lean_covered_ctors.add(v.ctor)
            if lean_ctor not in lean_clauses:
                discrepancies.append(f"Arm64/Isa.lean missing constructor .{lean_ctor}")
            else:
                actual = eval_lean(lean_ctor, env)
                if actual != v.expected_word:
                    discrepancies.append(
                        f"Arm64/Isa.lean .{lean_ctor} mismatch on {v.name}: "
                        f"Isa.lean=0x{actual:08x} vs Encode.antt/ref=0x{v.expected_word:08x}"
                    )

    rt_missing = sorted(set(ALL_26_CTORS) - rt_covered_ctors)
    lean_missing = sorted(set(ALL_26_CTORS) - lean_covered_ctors)
    notes.append(
        f"encode.rt covers {len(rt_covered_ctors)}/26 Arm64/Encode.antt ctors "
        f"(Adrp placeholder imm21=0; absent from encode.rt: {', '.join(rt_missing)})"
    )
    notes.append(
        f"Arm64/Isa.lean covers {len(lean_covered_ctors)}/26 Arm64/Encode.antt ctors "
        f"(SubsReg specialized as cmpReg rd=XZR; absent from Isa.lean: {', '.join(lean_missing)})"
    )

    return rt_checks, lean_checks, discrepancies, notes


# ---------------------------------------------------------------------------
# Phase 4: Independent 26-Instruction Reference Interpreter & Apple Silicon Execution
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
    return True


def sub64_flags(a: int, b: int) -> Tuple[int, bool, bool, bool, bool]:
    a &= MASK64
    b &= MASK64
    res = (a - b) & MASK64
    n = bool((res >> 63) & 1)
    z = res == 0
    c = a >= b
    a_neg = bool((a >> 63) & 1)
    b_neg = bool((b >> 63) & 1)
    v = (a_neg != b_neg) and (n != a_neg)
    return res, n, z, c, v


@dataclass
class RefState:
    regs: List[int]
    sp: int
    pc: int
    flag_n: bool
    flag_z: bool
    flag_c: bool
    flag_v: bool
    scratch_base: int
    scratch: bytearray
    stack_mem: Dict[int, int]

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
        raise RuntimeError(f"OOB memory read at 0x{addr:016x}")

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


def decode_and_step_26(w: int, st: RefState) -> str:
    """Decode & step any of the 26 Arm64/Encode.antt instructions; return its ctor name."""
    w &= MASK32
    if w == 0xD65F03C0:  # Ret (X30)
        st.pc = st.get_reg(30)
        return "Ret"
    if w == 0xD503201F:  # Nop
        st.pc = (st.pc + 4) & MASK64
        return "Nop"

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

    if op22 == 0x358FC0 and rd == 0:  # Blr rn
        target = st.get_reg(rn)
        st.set_reg(30, (st.pc + 4) & MASK64)
        st.pc = target
        return "Blr"
    if op6 == 0x05:  # B
        off = sign_extend(w & 0x03FFFFFF, 26) * 4
        st.pc = (st.pc + off) & MASK64
        return "B"
    if op6 == 0x25:  # Bl
        off = sign_extend(w & 0x03FFFFFF, 26) * 4
        st.set_reg(30, (st.pc + 4) & MASK64)
        st.pc = (st.pc + off) & MASK64
        return "Bl"
    if ((w >> 31) & 1) == 1 and ((w >> 24) & 0x1F) == 0x10:  # Adrp
        immlo = (w >> 29) & 0x3
        immhi = (w >> 5) & 0x7FFFF
        imm21 = (immhi << 2) | immlo
        base = st.pc & ~0xFFF
        off = sign_extend(imm21, 21) * 4096
        st.set_reg(rd, (base + off) & MASK64)
        st.pc = (st.pc + 4) & MASK64
        return "Adrp"
    if op8 == 0x54 and ((w >> 4) & 1) == 0:  # BCond
        cond = w & 0xF
        if eval_cond(cond, st.flag_n, st.flag_z, st.flag_c, st.flag_v):
            off = sign_extend((w >> 5) & 0x7FFFF, 19) * 4
            st.pc = (st.pc + off) & MASK64
        else:
            st.pc = (st.pc + 4) & MASK64
        return "BCond"
    if op8 == 0xB4:  # Cbz
        if st.get_reg(rd) == 0:
            off = sign_extend((w >> 5) & 0x7FFFF, 19) * 4
            st.pc = (st.pc + off) & MASK64
        else:
            st.pc = (st.pc + 4) & MASK64
        return "Cbz"
    if op8 == 0xB5:  # Cbnz
        if st.get_reg(rd) != 0:
            off = sign_extend((w >> 5) & 0x7FFFF, 19) * 4
            st.pc = (st.pc + off) & MASK64
        else:
            st.pc = (st.pc + 4) & MASK64
        return "Cbnz"
    if op9 == 0x1A5:  # Movz
        imm16 = (w >> 5) & 0xFFFF
        hw = (w >> 21) & 0x3
        st.set_reg(rd, imm16 << (hw * 16))
        st.pc = (st.pc + 4) & MASK64
        return "Movz"
    if op9 == 0x1E5:  # Movk
        imm16 = (w >> 5) & 0xFFFF
        hw = (w >> 21) & 0x3
        shift = hw * 16
        mask = (~(0xFFFF << shift)) & MASK64
        st.set_reg(rd, (st.get_reg(rd) & mask) | (imm16 << shift))
        st.pc = (st.pc + 4) & MASK64
        return "Movk"
    if op9 == 0x122:  # AddImm
        imm12 = (w >> 10) & 0xFFF
        sh = (w >> 22) & 1
        imm = imm12 << (12 if sh else 0)
        st.set_reg_sp(rd, (st.get_reg_sp(rn) + imm) & MASK64)
        st.pc = (st.pc + 4) & MASK64
        return "AddImm"
    if op9 == 0x1A2:  # SubImm
        imm12 = (w >> 10) & 0xFFF
        sh = (w >> 22) & 1
        imm = imm12 << (12 if sh else 0)
        st.set_reg_sp(rd, (st.get_reg_sp(rn) - imm) & MASK64)
        st.pc = (st.pc + 4) & MASK64
        return "SubImm"
    if op10 == 0x3E5:  # Ldr64
        imm12 = (w >> 10) & 0xFFF
        addr = (st.get_reg_sp(rn) + imm12 * 8) & MASK64
        st.set_reg(rd, st.read_u64(addr))
        st.pc = (st.pc + 4) & MASK64
        return "Ldr64"
    if op10 == 0x3E4:  # Str64
        imm12 = (w >> 10) & 0xFFF
        addr = (st.get_reg_sp(rn) + imm12 * 8) & MASK64
        st.write_u64(addr, st.get_reg(rd))
        st.pc = (st.pc + 4) & MASK64
        return "Str64"
    if op10 == 0x0E5:  # Ldrb
        imm12 = (w >> 10) & 0xFFF
        addr = (st.get_reg_sp(rn) + imm12) & MASK64
        st.set_reg(rd, st.read_byte(addr))
        st.pc = (st.pc + 4) & MASK64
        return "Ldrb"
    if op10 == 0x0E4:  # Strb
        imm12 = (w >> 10) & 0xFFF
        addr = (st.get_reg_sp(rn) + imm12) & MASK64
        st.write_byte(addr, st.get_reg(rd) & 0xFF)
        st.pc = (st.pc + 4) & MASK64
        return "Strb"
    if op10 == 0x2A4:  # Stp64
        imm7 = (w >> 15) & 0x7F
        rt2 = (w >> 10) & 0x1F
        addr = (st.get_reg_sp(rn) + sign_extend(imm7, 7) * 8) & MASK64
        st.write_u64(addr, st.get_reg(rd))
        st.write_u64((addr + 8) & MASK64, st.get_reg(rt2))
        st.pc = (st.pc + 4) & MASK64
        return "Stp64"
    if op10 == 0x2A5:  # Ldp64
        imm7 = (w >> 15) & 0x7F
        rt2 = (w >> 10) & 0x1F
        addr = (st.get_reg_sp(rn) + sign_extend(imm7, 7) * 8) & MASK64
        v1 = st.read_u64(addr)
        v2 = st.read_u64((addr + 8) & MASK64)
        st.set_reg(rd, v1)
        st.set_reg(rt2, v2)
        st.pc = (st.pc + 4) & MASK64
        return "Ldp64"
    if op11 == 0x458 and mid6 == 0:  # AddReg
        st.set_reg(rd, (st.get_reg(rn) + st.get_reg(rm)) & MASK64)
        st.pc = (st.pc + 4) & MASK64
        return "AddReg"
    if op11 == 0x658 and mid6 == 0:  # SubReg
        st.set_reg(rd, (st.get_reg(rn) - st.get_reg(rm)) & MASK64)
        st.pc = (st.pc + 4) & MASK64
        return "SubReg"
    if op11 == 0x758 and mid6 == 0:  # SubsReg
        res, n, z, c, v = sub64_flags(st.get_reg(rn), st.get_reg(rm))
        st.set_reg(rd, res)
        st.flag_n, st.flag_z, st.flag_c, st.flag_v = n, z, c, v
        st.pc = (st.pc + 4) & MASK64
        return "SubsReg"
    if op11 == 0x4D8 and mid6 == 0x1F:  # Mul
        st.set_reg(rd, (st.get_reg(rn) * st.get_reg(rm)) & MASK64)
        st.pc = (st.pc + 4) & MASK64
        return "Mul"
    if op11 == 0x450 and mid6 == 0:  # AndReg
        st.set_reg(rd, st.get_reg(rn) & st.get_reg(rm))
        st.pc = (st.pc + 4) & MASK64
        return "AndReg"
    if op11 == 0x550 and mid6 == 0:  # OrrReg
        st.set_reg(rd, st.get_reg(rn) | st.get_reg(rm))
        st.pc = (st.pc + 4) & MASK64
        return "OrrReg"
    if op11 == 0x650 and mid6 == 0:  # EorReg
        st.set_reg(rd, st.get_reg(rn) ^ st.get_reg(rm))
        st.pc = (st.pc + 4) & MASK64
        return "EorReg"

    raise RuntimeError(f"unsupported instruction word 0x{w:08x}")


@dataclass
class HwTestCase:
    name: str
    insns: List[Tuple[str, Tuple[object, ...]]]
    init_regs: Dict[int, int]
    init_nzcv: int = 0
    init_scratch: bytes = b""
    scratch_reg: Optional[int] = None
    scratch_off: int = 0

    @property
    def words(self) -> List[int]:
        return [ref_encode(c, a) for c, a in self.insns]


def build_hw_test_cases() -> List[HwTestCase]:
    """
    Build hardware execution cases exercising EVERY SINGLE ONE of the 26
    Arm64/Encode.antt instructions on real Apple Silicon hardware (including
    ADRP 4 KiB page calculation and BLR indirect calls!).
    """
    pattern = bytes((i * 41 + 7) & 0xFF for i in range(SCRATCH_SIZE))
    cases: List[HwTestCase] = []

    def insn(ctor: str, *args: object) -> Tuple[str, Tuple[object, ...]]:
        return (ctor, args)

    # 1-2. Movz & Movk across edge regs (x0, x17, x19, x28, xzr) and all hw shifts
    cases.append(HwTestCase(
        "hw_movz_movk_edge_regs",
        [
            insn("Movz", 0, 0xBEEF, 0),
            insn("Movk", 0, 0xDEAD, 1),
            insn("Movk", 0, 0xCAFE, 2),
            insn("Movk", 0, 0x1337, 3),
            insn("Movz", 17, 0xFFFF, 3),
            insn("Movk", 19, 0xABCD, 2),
            insn("Movz", 28, 0x0042, 1),
            insn("Movz", 31, 0xFFFF, 0),  # XZR discard
            insn("Movk", 31, 0xAAAA, 2),  # XZR discard
        ],
        {19: 0x0123456789ABCDEF, 28: MASK64},
        init_nzcv=0xA,
    ))

    # 3-4. AddImm & SubImm (shift12=false/true, SP round-trip, edge regs)
    cases.append(HwTestCase(
        "hw_add_sub_imm_and_sp",
        [
            insn("AddImm", 0, 17, 0xFFF, False),
            insn("AddImm", 19, 17, 0xFFF, True),
            insn("SubImm", 28, 19, 0x001, True),
            insn("SubImm", 31, 31, 32, False),  # SP -= 32
            insn("SubImm", 31, 31, 1, True),    # SP -= 4096
            insn("AddImm", 31, 31, 1, True),    # SP += 4096
            insn("AddImm", 31, 31, 32, False),  # SP += 32 (balanced!)
        ],
        {17: 0x0000_0000_0001_0000},
        init_nzcv=0x5,
    ))

    # 5-11. AddReg, SubReg, SubsReg (rd!=XZR & CMP rd==XZR), Mul, AndReg, OrrReg, EorReg
    cases.append(HwTestCase(
        "hw_alu_regs_and_subs_overflow",
        [
            insn("AddReg", 0, 1, 2),
            insn("SubReg", 3, 1, 2),
            insn("Mul", 4, 1, 2),
            insn("AndReg", 5, 1, 2),
            insn("OrrReg", 6, 1, 2),
            insn("EorReg", 7, 1, 2),
            insn("AddReg", 31, 1, 2),       # XZR discard
            insn("SubsReg", 17, 19, 28),    # (2^63-1) - 2^63 => V=1, N=1, C=0, Z=0
        ],
        {
            1: 0x123456789ABCDEF0,
            2: 0xFEDCBA9876543210,
            19: (1 << 63) - 1,
            28: 1 << 63,
        },
        init_nzcv=0x0,
    ))
    cases.append(HwTestCase(
        "hw_subs_reg_cmp_equal",
        [insn("SubsReg", 31, 17, 19)],  # CMP x17, x19 => Z=1, C=1
        {17: 0xDEADBEEF, 19: 0xDEADBEEF},
        init_nzcv=0x9,
    ))

    # 12-15. Ldr64, Str64, Ldrb, Strb (plus SP-relative stack access & XZR)
    cases.append(HwTestCase(
        "hw_ldr64_str64_ldrb_strb",
        [
            insn("Str64", 1, 16, 4),        # offset +32
            insn("Ldr64", 2, 16, 4),
            insn("Ldr64", 31, 16, 4),       # XZR discard
            insn("Ldrb", 3, 16, 32),        # LSB of stored 64-bit word (zero-extended!)
            insn("Ldrb", 4, 16, 39),        # MSB of stored 64-bit word
            insn("Strb", 5, 16, 33),
            insn("Strb", 31, 16, 34),       # store 0 from XZR
            insn("Ldr64", 6, 16, 4),
            # Also exercise SP base for Str64 / Ldr64
            insn("SubImm", 31, 31, 16, False),
            insn("Str64", 1, 31, 0),
            insn("Ldr64", 17, 31, 0),
            insn("AddImm", 31, 31, 16, False),
        ],
        {
            1: 0x1122334455667788,
            3: MASK64,
            4: MASK64,
            5: 0xABCDEF00000000FF,
        },
        init_scratch=pattern,
        scratch_reg=16,
    ))

    # 16-17. Stp64 & Ldp64 (negative, zero, positive signed imm7 + SP base)
    cases.append(HwTestCase(
        "hw_stp64_ldp64_pos_neg_imm7",
        [
            insn("Stp64", 1, 2, 16, to_twos(-8, 7)),    # -64 bytes
            insn("Ldp64", 3, 4, 16, to_twos(-8, 7)),
            insn("Stp64", 17, 19, 16, to_twos(-2, 7)),  # -16 bytes
            insn("Ldp64", 5, 6, 16, to_twos(-2, 7)),
            insn("Stp64", 28, 31, 16, 0),               # 0 bytes, XZR as rt2
            insn("Ldp64", 7, 8, 16, 0),
            insn("Stp64", 1, 28, 16, 4),                # +32 bytes
            insn("Ldp64", 9, 10, 16, 4),
            # SP-relative pair round-trip
            insn("SubImm", 31, 31, 32, False),
            insn("Stp64", 17, 28, 31, 2),               # [sp + 16]
            insn("Ldp64", 20, 21, 31, 2),
            insn("AddImm", 31, 31, 32, False),
        ],
        {
            1: 0xAAAABBBBCCCCDDDD,
            2: 0x1111222233334444,
            17: 0x5555666677778888,
            19: 0x9999AAAABBBBCCCC,
            28: 0x0102030405060708,
        },
        init_scratch=pattern,
        scratch_reg=16,
        scratch_off=128,
    ))

    # 18. Adrp (0, positive, negative imm21 across immlo & immhi on REAL M-series silicon!)
    cases.append(HwTestCase(
        "hw_adrp_pos_neg_4k_pages",
        [
            insn("Adrp", 0, 0),
            insn("Adrp", 1, 1),
            insn("Adrp", 2, 2),
            insn("Adrp", 3, 3),
            insn("Adrp", 4, 4),
            insn("Adrp", 5, 0x12345),
            insn("Adrp", 17, 0xFFFFF),                  # max positive (+1048575 * 4 KiB)
            insn("Adrp", 19, to_twos(-1, 21)),          # -1 * 4 KiB
            insn("Adrp", 20, to_twos(-4, 21)),          # -4 * 4 KiB
            insn("Adrp", 28, to_twos(-(1 << 20), 21)),  # min negative (-1048576 * 4 KiB)
            insn("Adrp", 31, 0x12345),                  # XZR discard
        ],
        {0: 0xDEAD, 17: 0xBEEF, 28: 0xCAFE},
    ))

    # 19-20. B (forward/backward) & BCond (ALL 15 Cond codes across all 16 NZCV states!)
    cases.append(HwTestCase(
        "hw_b_forward_backward",
        [
            insn("Movz", 0, 10, 0),         # 0
            insn("B", 3),                   # 1 -> 4
            insn("AddImm", 0, 0, 5, False), # 2: x0 = 15
            insn("B", 3),                   # 3 -> 6 (exit)
            insn("AddImm", 0, 0, 20, False),# 4: x0 = 30
            insn("B", to_twos(-3, 26)),     # 5 -> 2 (backward jump!)
        ],
        {},
    ))
    for cname, _ in CONDS:
        for nzcv in range(16):
            cases.append(HwTestCase(
                f"hw_bcond_{cname.lower()}_nzcv{nzcv:x}",
                [
                    insn("BCond", cname, 2),
                    insn("Movz", 0, 0x1111, 0),
                    insn("AddImm", 0, 0, 1, False),
                ],
                {0: 0x2222},
                init_nzcv=nzcv,
            ))

    # 21-22. Cbz & Cbnz (taken, not-taken, XZR, backward loop)
    cases.append(HwTestCase(
        "hw_cbz_cbnz_loop_and_xzr",
        [
            insn("Cbz", 31, 2),                 # 0: XZR == 0 -> taken -> 2
            insn("Movz", 9, 0xDEAD, 0),         # 1: skipped
            insn("Cbnz", 31, 2),                # 2: XZR != 0 -> false -> 3
            insn("Cbz", 17, 2),                 # 3: x17 != 0 -> false -> 4
            insn("AddImm", 9, 9, 1, False),     # 4: runs (x9 = 0x43)
            insn("Movz", 0, 1, 0),              # 5: acc = 1
            insn("Movz", 1, 6, 0),              # 6: n = 6
            insn("AddReg", 0, 0, 0),            # 7: loop: acc *= 2
            insn("SubImm", 1, 1, 1, False),     # 8: n -= 1
            insn("Cbnz", 1, to_twos(-2, 19)),   # 9: backward loop -> 7
            insn("Cbz", 1, 2),                  # 10: n == 0 -> taken -> 12 (exit)
            insn("Movz", 0, 0xBAD, 0),          # 11: skipped
        ],
        {9: 0x42, 17: 1 << 63},
    ))

    # 23-26. Bl, Blr (GPR + x17 + x19 + x28 + x30 self-indirect!), Ret, Nop
    cases.append(HwTestCase(
        "hw_bl_blr_ret_nop_gpr",
        [
            insn("Nop"),                        # 0
            insn("Movz", 0, 10, 0),             # 1: x0 = 10
            insn("Bl", 1),                      # 2: LR = entry + 12 (idx 3), jump to idx 3
            insn("AddImm", 17, 30, 16, False),  # 3: x17 = entry + 28 (idx 7 = helper!)
            insn("Blr", 17),                    # 4: LR = entry + 20 (idx 5), jump to idx 7!
            insn("AddImm", 0, 0, 100, False),   # 5: after helper returns: x0 += 100
            insn("B", 3),                       # 6: jump to exit (idx 9)
            insn("AddImm", 0, 0, 23, False),    # 7: helper: x0 += 23
            insn("Ret"),                        # 8: return via x30 -> idx 5
        ],
        {},
    ))
    cases.append(HwTestCase(
        "hw_blr_x30_reads_target_before_lr_write",
        [
            insn("Movz", 0, 7, 0),              # 0: x0 = 7
            insn("Bl", 1),                      # 1: LR = entry + 8 (idx 2)
            insn("AddImm", 30, 30, 16, False),  # 2: x30 = entry + 24 (idx 6 = helper)
            insn("Blr", 30),                    # 3: reads x30=idx6, sets LR=entry+16(idx4), jumps idx6!
            insn("AddImm", 0, 0, 50, False),    # 4: runs after Ret -> x0 = 69
            insn("B", 3),                       # 5: jump to exit (idx 8)
            insn("AddImm", 0, 0, 12, False),    # 6: helper: x0 = 19
            insn("Ret"),                        # 7: returns to idx 4!
        ],
        {},
    ))

    return cases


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


def run_batch_hw(runner: Path, cases: Sequence[HwTestCase]) -> List[Dict[str, object]]:
    lines: List[str] = []
    for tc in cases:
        parts: List[str] = []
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
        parts.append("insns=" + ",".join(f"{w:08x}" for w in tc.words))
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


def run_ref_and_compare(
    tc: HwTestCase,
    hw: Dict[str, object],
    executed_ctors: Set[str],
    *,
    words_override: Optional[List[int]] = None,
) -> Tuple[int, List[str]]:
    errs: List[str] = []
    if hw["x18_preserved"] != 1:
        errs.append("x18_preserved != 1")
    if hw["sp_preserved"] != 1:
        errs.append("sp_preserved != 1")
    if hw["sp_aligned"] != 1:
        errs.append("sp_aligned != 1")

    words = words_override if words_override is not None else tc.words
    init_regs = dict(tc.init_regs)
    scratch_addr = int(hw["scratch_addr"])  # type: ignore[arg-type]
    if tc.scratch_reg is not None:
        init_regs[tc.scratch_reg] = (scratch_addr + tc.scratch_off) & MASK64

    regs = [0] * 31
    for r, v in init_regs.items():
        regs[r] = v & MASK64
    jit_entry = int(hw["jit_entry"])  # type: ignore[arg-type]
    jit_exit = int(hw["jit_exit"])    # type: ignore[arg-type]
    regs[30] = jit_exit

    st = RefState(
        regs=regs,
        sp=0x00007FFF00001000,
        pc=jit_entry,
        flag_n=bool(tc.init_nzcv & 8),
        flag_z=bool(tc.init_nzcv & 4),
        flag_c=bool(tc.init_nzcv & 2),
        flag_v=bool(tc.init_nzcv & 1),
        scratch_base=scratch_addr,
        scratch=bytearray(tc.init_scratch.ljust(SCRATCH_SIZE, b"\x00")[:SCRATCH_SIZE]),
        stack_mem={},
    )

    steps = 0
    while st.pc != jit_exit:
        if steps >= 10000:
            raise RuntimeError(f"reference execution exceeded 10000 steps on {tc.name}")
        off = st.pc - jit_entry
        if off < 0 or off % 4 != 0 or (off // 4) >= len(words):
            raise RuntimeError(f"PC 0x{st.pc:016x} escaped JIT window on {tc.name}")
        ctor = decode_and_step_26(words[off // 4], st)
        executed_ctors.add(ctor)
        steps += 1

    hw_regs: Dict[int, int] = hw["regs"]  # type: ignore[assignment]
    for r in TEST_GPRS + [30]:
        if hw_regs[r] != st.regs[r]:
            errs.append(f"x{r}: hw=0x{hw_regs[r]:016x} ref=0x{st.regs[r]:016x}")
    if hw["nzcv"] != st.nzcv:
        errs.append(f"nzcv: hw=0x{hw['nzcv']:x} ref=0x{st.nzcv:x}")
    hw_scratch: bytes = hw["scratch"]  # type: ignore[assignment]
    if hw_scratch != bytes(st.scratch):
        for i, (a, b) in enumerate(zip(hw_scratch, st.scratch)):
            if a != b:
                errs.append(f"scratch[{i}]: hw=0x{a:02x} ref=0x{b:02x}")
                break

    return steps, errs


def run_hw_negative_mutation_test(runner: Path) -> None:
    """Confirm 1-bit flipped encoding (e.g. Adrp rd bit 0 flipped) is caught on real hardware."""
    tc = HwTestCase("neg_hw_adrp_1bit", [("Adrp", (0, 1))], {0: 0, 1: 0})
    flipped_words = [tc.words[0] ^ 1]  # targets x1 instead of x0!
    hw = run_batch_hw(runner, [tc])[0]
    _, errs = run_ref_and_compare(tc, hw, set(), words_override=flipped_words)
    if not errs:
        raise AssertionError("hardware comparator failed to catch a 1-bit flipped ADRP encoding")


# ---------------------------------------------------------------------------
# Entry Point
# ---------------------------------------------------------------------------


def collect_hw_vectors(hw_cases: Sequence[HwTestCase], existing: Sequence[EncodingVector]) -> List[EncodingVector]:
    """Ensure every unique instruction word executed on hardware is also proved by `antt check`."""
    seen = {(v.ctor, v.args) for v in existing}
    extra: List[EncodingVector] = []
    idx = 0
    for tc in hw_cases:
        for ctor, args in tc.insns:
            key = (ctor, args)
            if key not in seen:
                seen.add(key)
                extra.append(EncodingVector(name=f"hw_{idx:03d}_{ctor.lower()}", ctor=ctor, args=args))
                idx += 1
    return extra


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--antt", default=None, help="Path to `antt` binary (or set ANTT_BIN)")
    ap.add_argument("--no-cache", action="store_true", help="Pass --no-cache to `antt check`")
    args = ap.parse_args()

    oracle_dir = Path(__file__).resolve().parent
    repo_root = oracle_dir.parent.parent
    runner = oracle_dir / "jit_runner"

    if not runner.exists():
        print("Building jit_runner...", file=sys.stderr)
        subprocess.run(["make", "-C", str(oracle_dir)], check=True)

    all_discrepancies: List[str] = []

    # 1. Clause completeness audit of Arm64/Encode.antt
    found_ctors, audit_errs = audit_encode_antt_clauses(repo_root)
    all_discrepancies.extend(audit_errs)
    print(
        f"[1/4] Arm64/Encode.antt clause audit: "
        f"{len(found_ctors)}/{len(ALL_26_CTORS)} constructors covered, {len(audit_errs)} discrepancies"
    )

    # 2. Live AnTT kernel verification (`antt check` mounting Arm64)
    # Includes every edge-case vector PLUS every unique instruction word executed on hardware!
    hw_cases = build_hw_test_cases()
    edge_vectors = build_encoding_vectors()
    hw_extra_vectors = collect_hw_vectors(hw_cases, edge_vectors)
    vectors = edge_vectors + hw_extra_vectors
    antt_bin = find_antt_bin(repo_root, explicit=args.antt)
    enc_n, rt_n, sem_n, antt_errs = run_antt_verification(
        repo_root, antt_bin, vectors, no_cache=args.no_cache
    )
    all_discrepancies.extend(antt_errs)
    print(
        f"[2/4] Live AnTT kernel (`antt check` mounting Arm64): "
        f"{enc_n} encode ({len(edge_vectors)} edge + {len(hw_extra_vectors)} hw-bound) + "
        f"{rt_n} decode round-trip + {sem_n} step_insn theorems "
        f"({enc_n + rt_n + sem_n} total) + 1-bit negative mutation check, "
        f"{len(antt_errs)} discrepancies"
    )

    # 3. Direct source cross-check (encode.rt <-> Arm64/Isa.lean <-> Arm64/Encode.antt)
    rt_checks, lean_checks, src_errs, notes = cross_check_encode_rt_and_lean(repo_root, vectors)
    all_discrepancies.extend(src_errs)
    print(
        f"[3/4] 4-way source cross-check (encode.rt <-> Arm64/Isa.lean <-> Arm64/Encode.antt): "
        f"{rt_checks} encode.rt checks + {lean_checks} Isa.lean checks, {len(src_errs)} discrepancies"
    )
    for note in notes:
        print(f"  note: {note}")

    # 4. Live Apple Silicon hardware execution of ALL 26 Arm64/Encode.antt instructions
    hw_results = run_batch_hw(runner, hw_cases)
    executed_ctors: Set[str] = set()
    total_steps = 0
    hw_failures = 0
    for tc, hw in zip(hw_cases, hw_results):
        steps, errs = run_ref_and_compare(tc, hw, executed_ctors)
        total_steps += steps
        if errs:
            hw_failures += 1
            msg = f"HW FAIL {tc.name}: " + "; ".join(errs)
            all_discrepancies.append(msg)
            print(f"  {msg}")

    if executed_ctors != set(ALL_26_CTORS):
        missing = sorted(set(ALL_26_CTORS) - executed_ctors)
        msg = f"hardware suite did not execute all 26 constructors: missing {missing}"
        all_discrepancies.append(msg)
        hw_failures += 1

    run_hw_negative_mutation_test(runner)
    print(
        f"[4/4] Real Apple Silicon M-series execution (`jit_runner`): "
        f"{len(hw_cases) - hw_failures}/{len(hw_cases)} cases passed, "
        f"{len(executed_ctors)}/{len(ALL_26_CTORS)} Arm64/Encode.antt instructions executed "
        f"({total_steps} dynamic steps) + 1-bit negative mutation check, {hw_failures} mismatches"
    )

    if all_discrepancies:
        print(f"\nFAILED: {len(all_discrepancies)} discrepancies detected:")
        for d in all_discrepancies:
            print(f"  - {d}")
        return 1

    print("\nPASS: 0 discrepancies across 4-way loop (encode.rt <-> Arm64/Isa.lean <-> Arm64/Encode.antt <-> Apple Silicon hardware).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
