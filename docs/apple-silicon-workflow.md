# Apple Silicon Developer Workflow

Notes on developing, verifying, and running Rattle from an Apple Silicon (`arm64`) macOS machine today, and how the fork's AArch64 Linux ELF roadmap closes the gap.

## Native Apple Silicon Loop (Zero SSH, Available Now)

Since PRs `#16`–`#41` merged on `wcygan/rattle` (`main` at `b01047b92`), Rattle runs natively on Apple Silicon macOS with zero remote host or containers (see [`darwin-checkpoint-2026-12-19.md`](darwin-checkpoint-2026-12-19.md) and [`skills/darwin-arm64/SKILL.md`](../skills/darwin-arm64/SKILL.md)):

```bash
./rattle/build/rattle-darwin check path/to/file.rt
RATTLE_REMOTE_HOST="" ./rattle/scripts/darwin-dev.sh {check,prove,build,run} path/to/file.rt
./rattle/scripts/arm64-diff-test.sh   # 29/29 differential micro-tests match x86-64
```

Measured local timings: `check` ~21–24 ms, `prove` (session prep) ~17 ms, `build` ~63 ms, `run` ~329 ms.

## Why x86-64 Linux Is Still Used for `-O3` / AVX-512 / Full Compiler Proofs

The `-O3` optimizing backend, AVX-512 examples, and full compiler-refinement proofs (`IsCompiledFrom`) currently target **`x86_64-linux`** (ELF64, musl/syscall runtime, x86-64-v3). The Darwin backend is currently the unproved single-pass `arm64_baseline` path.

## Empirical Rosetta 2 (`linux/amd64` Container) Results

Running `grep -m1 -oE 'avx|avx2|avx512f|bmi1|bmi2|fma' /proc/cpuinfo` inside an OrbStack `linux/amd64` container under Rosetta 2 shows:
- **Exposed:** `bmi1`, `bmi2`, `fma`
- **Not exposed:** `avx`, `avx2`, `avx512f`

Tested compiled Rattle binaries inside the `linux/amd64` container:

| Binary | Build Mode | Result under Rosetta 2 |
|---|---|---|
| Hello World (`println!`) | `--unproved --baseline` | `hello from rattle` (`exit 0`) |
| Hello World (`println!`) | `--unproved -O3` | `hello from rattle` (`exit 0`) |
| `//tests/programs/cat` | Verified Bazel build | `hello` (`exit 0`) |
| `//examples/zlib` (`faster`) | Verified Bazel build | Compressed `hello\n` to 14 bytes (`exit 0`) |
| `//examples/zlib` (`assembly`) | Verified AVX-512 `asm fn` | Hung / timed out after 10s (requires AVX-512) |

**Takeaway:** Baseline and scalar/non-AVX2 `-O3` binaries run cleanly under Rosetta 2 in OrbStack `linux/amd64`, whereas AVX-512 (and heavy AVX2-emitted) binaries will fail or hang because Rosetta 2 does not expose AVX/AVX2/AVX-512.

## Practical Workflows Today

1. **Native Apple Silicon macOS (recommended for daily development):**
   - Use `./rattle/build/rattle-darwin` and `RATTLE_REMOTE_HOST="" ./rattle/scripts/darwin-dev.sh {check,prove,build,run}` (~17–330 ms local loop), plus `./rattle/scripts/arm64-diff-test.sh` (29/29 parity tests).
2. **Remote x86-64 Linux workstation/VM (for full proofs, `-O3`, & AVX-512):**
   - Run `build/rattle`, Bazel proof verification, and AVX2/AVX-512 benchmarks on an x86-64-v3 Linux host over SSH.
   - Track multi-hour bootstraps with [`rattle/tools/bootstrap-monitor/check_rattle.py`](../rattle/tools/bootstrap-monitor/check_rattle.py).
3. **Local OrbStack `linux/amd64` container (fallback for non-AVX Linux binaries):**
   - Test `--baseline` or non-AVX Linux binaries under Rosetta 2.
3. **Native AArch64 Linux ELF roadmap (`#6`):**
   - **Step 1 (`#1`):** Standalone `.rtb`/`.rtm` MIR reader ([`rattle/tools/mir-dump`](../rattle/tools/mir-dump/README.md)) — working.
   - **Step 2 (`#2`):** Minimal AArch64 Linux Hello World emitter tested natively in an `arm64` Linux container on Apple Silicon.
   - **Steps 3–5 (`#3`–`#5`):** `arm64/` assembler, `arm64_baseline/` codegen, `runtime/` + `std` port, and `BuildTarget::Aarch64Linux` ELF64 (`EM_AARCH64 = 183`) linker.
   - **Self-hosted ARM64 host (`#12`):** Cross-compile `antt` (`aarch64-unknown-linux-musl`) and `rattle` itself so full MIR verification runs natively on Apple Silicon Linux containers.
