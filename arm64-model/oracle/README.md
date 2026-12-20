# Apple Silicon AArch64 Hardware Differential Oracle

Executes 32-bit AArch64 instruction words directly on Apple Silicon via `MAP_JIT` (`pthread_jit_write_protect_np` + `sys_icache_invalidate`) and cross-checks post-execution state (`x0..x17`, `x19..x28`, `x30`, `NZCV`, 256-byte scratch buffer, `x18_preserved`, `sp_preserved`, `sp_aligned`) against `rattle/compiler/backend/arm64/src/encode.rt` and `arm64-model/Arm64/{Isa,Semantics}.lean`.

## Usage

```bash
cd arm64-model/oracle
make test          # builds jit_runner and runs the full differential suite
python3 check_antt_encodings.py  # 4-way check: Arm64/Encode.antt (via `antt check`) <-> encode.rt <-> Isa.lean <-> M-series hardware
make clean         # removes compiled binary
```

`check_antt_encodings.py` mounts `arm64-model/antt` in a temporary AnTT project, proves all 26 instruction encodings/round-trips/semantics with `antt check`, and executes every word on Apple Silicon via `jit_runner`.

Standalone execution of raw 32-bit hex instruction words:

```bash
./jit_runner --x1 0x10 --x2 0x20 8b020020          # add x0, x1, x2
./jit_runner --scratch-reg 0 --x1 0x2a f9000001    # str x1, [x0, #0]
```

## Scope & Limits

- Covers all 24 Stage-0 core instructions plus `SubsImm`, `CmpReg`, `LslReg`, `LsrReg`, `Udiv`, and `Str32` (30 total).
- Never writes or clobbers Darwin-reserved `x18`; reserves `x29` for the host trampoline state pointer.
- Does not model privileged/system traps (`svc`, `hvc`, `brk`), floating-point/NEON, or faults (unmapped memory, `ret xzr`).
