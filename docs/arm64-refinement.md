# Formally Proved ARM64 Refinement (`aarch64-apple-darwin`)

This document summarizes the AnTT formal model, refinement bridge, hardware differential oracle, and companion compiler fixes on branch `darwin/arm64-refinement`.

## Overview & Architecture

Rattle's core refinement framework (`rattle/compiler/backend/refinement/{behavior,function,instances,threads}`) quantifies over the abstract `RattleFunction.Processor.Processor` interface (`refinement/function/src/Processor.antt`). The ARM64 refinement library (`rattle/compiler/backend/refinement/arm64/`) instantiates that interface directly for Apple Silicon AAPCS64 and connects machine execution to `RattleBehavior.Behavior.Allows` without weakening existing `x86_64-linux` contracts or proofs.

Key Apple AAPCS64 invariants modeled and proved:

- Argument/return registers: `x0..x7` (`x8` indirect result / sret)
- Witness-table pointer: `x17` (mirrors x86-64 `r10`)
- Platform-reserved register: `x18` (never read, written, or spilled)
- TLS delta register: `x28` (callee-saved)
- Link register: `x30` (`LR`)
- Stack alignment: `sp % 16 == 0` at every modeled step
- Darwin VM page size: `16384` bytes (`16 KiB`, shift `14`)

## Verified Module & Theorem Inventory

All `.antt` modules below are checked with `antt check --no-cache` with **0 rejected declarations, 0 holes, and 0 axioms/postulates** (22 `.antt` files audited across both trees).

### 1. `arm64-model/antt/` (`Arm64` — 13 modules, 264 declarations)

| Module | Declarations | Role |
|---|---:|---|
| `Arm64/Base.antt` | 19 | Bitwidth helpers (`u8`, `u32`, `u64`) and arithmetic primitives |
| `Arm64/State.antt` | 37 | Machine state (`Regs`, `Mem`, NZCV, `read_u32`, `write_u32`, `PreservesX18`, `SpAligned16`) |
| `Arm64/Insn.antt` | 2 | 26 Stage-0 AArch64 instructions (`Insn`) and well-formedness (`InsnWf`) |
| `Arm64/Decode.antt` | 1 | Bit-exact 32-bit instruction decoder |
| `Arm64/Encode.antt` | 1 | Bit-exact 32-bit instruction encoder |
| `Arm64/Semantics.antt` | 4 | Small-step operational semantics (`step_insn`, `step`, `run`) |
| `Arm64/MachO.antt` | 41 | Pure-AnTT 64-bit Mach-O executable (`MH_EXECUTE`) emitter, 16 KiB alignment, `LC_MAIN`, and memory loader |
| `Arm64/Lib.antt` | 40 | Library root and re-exports |
| `Arm64/Proofs/Invariants.antt` | 18 | Universal `preserves_x18`, `step_preserves_x18`, `preserves_sp_aligned`, `step_preserves_sp_aligned` |
| `Arm64/Proofs/Roundtrip.antt` | 29 | Universal `decode_encode : (i : Insn) -> InsnWf i -> decode (encode i) = some i` across all 26 instructions |
| `Arm64/Proofs/StepLemmas.antt` | 36 | `step_of_encoded` and 12 core Stage-0 transition lemmas |
| `Arm64/Proofs/MachOProofs.antt` | 36 | `u32_le_roundtrip`, `u64_le_roundtrip`, `macho_header_magic`, `macho_text_page_aligned`, `encode_lt_u32`, `macho_read_u32_nth`, `macho_fetch_decode_nth`, `macho_main_42_end_to_end` |
| `Arm64/Proofs/Lib.antt` | 0 | Proofs root and re-exports |

Result: `13 module(s), 264 declaration(s) admitted, 0 not, in 0.54 s` (with 47 dependency modules).

### 2. `rattle/compiler/backend/refinement/arm64/` (`RattleArm64` — 9 modules, 232 declarations)

| Module | Declarations | Role |
|---|---:|---|
| `src/Instruction.antt` | 19 | Instruction wrapper and state bridge |
| `src/Processor.antt` | 3 | `RattleFunction.Processor` instantiation for Apple Silicon AAPCS64 |
| `src/DarwinAbi.antt` | 13 | Darwin Stage-0 ABI specification (`x0..x7`, `x8`, `x17`, `x18`, `x28`, `x30`, `sp`) |
| `src/Stage0.antt` | 50 | `main_42_implements`, `add_u64_implements` (universal over `a, b : u64`), `main_42_allows`, `main_42_exits_42` against `RattleBehavior.Behavior.Allows` |
| `src/ControlFlow.antt` | 28 | `max_u64_implements` (branching `SubsReg`, `BCond Cond.CC`, `B`, `Movz`, `AddReg`, `Ret`, universal over `a, b : u64`) |
| `src/Memory.antt` | 33 | `darwin_frame_abi`, 64-bit LE memory lemmas, `spill_id_u64_invariants`, `spill_id_u64_implements` (16-byte stack frame, universal over `a : u64`) |
| `src/Calls.antt` | 29 | 2-function program (`caller_fn` + `Stage0.add_u64_fn`) composed via `RattleFunction.Proofs.Compose.functions_compose` into `WholeSimulation` |
| `src/ExprCompiler.antt` | 57 | `Expr` (`Const`, `Add`, `Sub`, `Mul`, `BitAnd`, `BitOr`, `BitXor`, `IfZero`), `compile_expr`, `compile_expr_abi_safe`, `compile_expr_wf`, universal `compile_expr_correct` |
| `src/Lib.antt` | 0 | Library root and re-exports |

Result: `17 libraries checked together: 303 module(s), 6188 declaration(s) admitted, 0 not, in 2.02 s`.

### 3. `arm64-model/oracle/` (4-Way Apple Silicon Hardware Differential Oracle)

Cross-checks four independent representations against real Apple Silicon execution (`MAP_JIT` via `jit_runner.c`):

- `rattle/compiler/backend/arm64/src/encode.rt` (compiler encoder)
- `arm64-model/Arm64/Isa.lean` (Lean 4 reference model)
- `arm64-model/antt/Arm64/{Encode,Decode,Semantics}.antt` (AnTT kernel model)
- Apple Silicon hardware execution (`jit_runner`)

Verified results:

- `diff_test.py`: 52 encoding cross-checks (0 discrepancies), 15/15 negative mutation self-tests, 550/550 hardware executions (2,432 instruction words, 0 mismatches).
- `check_antt_encodings.py`: 26/26 constructor audit, 535 live AnTT kernel checks (250 encode + 250 decode round-trip + 35 `step_insn` theorems) + 1-bit negative mutation check, 218 `encode.rt` + 165 `Isa.lean` checks, 251/251 hardware executions (700 dynamic steps), 0 discrepancies.
- Native execution smoke test: the exact two proved 32-bit machine words for `Stage0.main_42` (`0xd2800540` = `Movz X0 42 0`, `0xd65f03c0` = `Ret`) execute natively on Apple Silicon and exit with status `42`.

## Companion Compiler Fixes on This Branch

1. **Zero-sized static Mach-O section padding (`arm64_baseline/src/macho_full.rt`):** Pads sections that carry symbols so no `N_SECT` symbol receives `n_sect = 0`. Eliminates the `ld: warning:` emitted when linking `darwin_kv`.
2. **Memoized `TypeRegistry` layouts & stack-safe recursion (`arm64_baseline/src/layout.rt`):**
   - Adds `param_count`, `cached_closed_layout`, and `cached_used_params` on `OwnedTypeDef` (with `dirty` cache invalidation on `TypeRegistry`) so unused generic parameters on pointer containers (`Box`, `Vec`, `NonNull`, `HashMap`) are skipped and closed `ItemId` layouts are memoized in O(1).
   - Replaces recursive `.iter().map(...).collect()` calls (which created ~250 KiB live stack frames per recursion level in unoptimized code) with plain loops and an inline 8-element buffer (frames reduced to 0.2–4.9 KiB).
   - Uses a unified `MAX_LAYOUT_DEPTH = 128` for both host and self-hosted builds, giving a **21.8× faster** 75-crate compile (1.63s vs 35.57s), 0 stack overflow on `std.rtg`, and 0 function-size diffs outside `layout.rt`.

## Trusted Computing Base (TCB) & Next Milestones

What is inside the TCB today:

- The AnTT proof checker binary (`antt/target/release/antt`, with native `nat`/`char`/`string` extensions enabled in the project files).
- The `Arm64.Semantics` and `Arm64.MachO` specifications (validated empirically by the 4-way hardware oracle and native execution test).
- macOS kernel Mach-O loader (`dyld` / XNU) and `libSystem.B.dylib` for full native executables.
- The `arm64_baseline` compiler itself remains `--unproved` (`proved = False`) for general programs outside the verified `Stage0` / `Stage1` / `ExprCompiler` theorems.

Next milestones toward full `IsCompiledFromDarwin`:

1. Extend `RattleLanguage.Target` (`logic/semantics/language/src/Target.antt`) with an `aarch64_darwin` target (`page_size = 16384`) so `MapPages`, `RattleThreads`, and `RattleBehavior.Budget` generalize cleanly beyond `x86_64` (`4096`).
2. Formalize the `runtime/darwin/` ABI contract (`libSystem.B.dylib` wrappers, `x28` TLS delta, variadic stack arguments, 16 KiB pages).
3. Scale the verified lowering proofs from `ExprCompiler` / `Calls` / `Memory` / `ControlFlow` to full MIR-to-ARM64 lowering (`arm64_baseline`) and Mach-O relocation linking.

## Reproduction Commands

```bash
# Full AnTT proof check + axiom/hole audit + 4-way hardware oracle + native main_42 execution
./rattle/scripts/arm64-refinement-check.sh

# Self-hosted Darwin compiler smoke matrix (codesign, x18/w18==0, 35 probes, darwin_kv check)
./rattle/scripts/arm64-selfhost-smoke.sh

# Differential micro-tests against x86-64 semantics
./rattle/scripts/arm64-diff-test.sh

# Zero-SSH end-to-end stdlib app on Apple Silicon
RATTLE_REMOTE_HOST="" ./rattle/scripts/darwin-dev.sh run rattle/examples/darwin_kv/src/main.rt
```
