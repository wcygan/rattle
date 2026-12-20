# Working with this repository

Rattle is a Rust-like language whose contracts and proofs are written in AnTT, a proof assistant. Neither is Rust, Lean or Agda, so read the matching skill before you write any.

| To write | Read |
|---|---|
| Rattle code, contracts or proofs (`.rt` files, `specs/`, `proofs/`) | [skills/rattle/SKILL.md](skills/rattle/SKILL.md), then the one below |
| AnTT definitions or proofs (`.antt` files) | [skills/antt/SKILL.md](skills/antt/SKILL.md) |
| Native macOS Apple Silicon (`aarch64-apple-darwin`) backend, runtime, or CLI | [skills/darwin-arm64/SKILL.md](skills/darwin-arm64/SKILL.md) |

The compiler has to be [built from source](rattle/README.md#building-from-source) first, which takes hours. Check for `rattle/build/rattle` (Linux) or `rattle/build/rattle-darwin` (Apple Silicon) before you start that.

## Fork extensions (`wcygan/rattle`)

This fork extends Rattle with **native Apple Silicon macOS (`aarch64-apple-darwin`) support** (PRs `#16`–`#41` merged; see [docs/darwin-checkpoint-2026-12-19.md](docs/darwin-checkpoint-2026-12-19.md) and [docs/macos-aarch64-blueprint.md](docs/macos-aarch64-blueprint.md)), alongside an AArch64 Linux ELF roadmap (#6), developer tooling, demo benchmarks, and documentation (#7–#11).

### Current checkpoint (`main` at `b01047b92`, PRs `#16`–`#41` merged)
- **Native Apple Silicon loop (zero SSH, zero remote host):**
  ```bash
  ./rattle/build/rattle-darwin check path/to/file.rt
  RATTLE_REMOTE_HOST="" ./rattle/scripts/darwin-dev.sh {check,prove,build,run} path/to/file.rt
  ./rattle/scripts/arm64-diff-test.sh   # 29/29 differential micro-tests match x86-64
  ```
- **Local timings:** `check` ~21–24 ms, `prove` (session prep) ~17 ms, `build` ~63 ms, `run` ~329 ms.
- **Working now:** `arm64/` assembler, `arm64_baseline/` single-pass Mach-O backend (`proved = False`), `runtime/darwin/` (all 15 ops + 302/302 `libSystem.B.dylib` `#[system_call]` shims), `std::os::darwin` (`errno`, `kqueue`, 144B Darwin `struct stat`, NEON `window.rt`), `antt` in-memory `dyld` `LC_UUID` caching (~30×–50× warm speedup), `#![targets("x86_64-linux", "aarch64-apple-darwin")]` across 60 crates, `--target` CLI wiring, and 3 formally proved parser fixes (`#39`, 51/51 syntax tests).
- **v1 scope & known follow-ups:** Single-pass `arm64_baseline` (`--unproved`, no `-O3` or `IsCompiledFromDarwin` refinement proofs yet). Open follow-ups: 3 self-hosted edge cases (`valid.rt`, `fs.rt`, `fab.rt`), `cli/darwin` `.antt` emission & `core..std` auto-discovery, `library/std/src/os/darwin.rt:446` theorem failure, and 8 cataloged parser/macro bugs (see [docs/darwin-checkpoint-2026-12-19.md](docs/darwin-checkpoint-2026-12-19.md)).

### Non-negotiable Apple AAPCS64 invariants
- Never read, write, or spill `x18`/`w18` (Apple-reserved).
- Keep `sp` 16-byte aligned at all times and use 16 KiB `PAGE_SIZE` (`16384`, shift `14`).
- Pass unnamed/variadic C args on the stack (or use non-variadic wrappers) and emit leading `_` Mach-O symbols.
- Use callee-saved `x28` for TLS delta (never write `tpidrro_el0`) and `x17` for the witness-table pointer (mirrors x86-64 `r10`).
- Zero-/sign-extend narrow integer args when calling `libSystem.B.dylib`; zero raw `svc #0x80`.

### Architectural context that saves time
- **Fast iteration without rebuilding the compiler:** Once `rattle/build/rattle` exists, `./bootstrap.sh build/rattle` still takes ~45 min, whereas standalone crates compile in seconds with `rattle/build/rattle build --unproved --incremental`. `rattle bodies` (`.rtb`) and `rattle mir` (`.rtm`) emit binary `encoding::to_bytes` MIR readable via `compiler/backend/bodies`, `compiler/mir`, and `compiler/encoding`.
- **Key platform coupling points:**
  - `compiler/resolve/src/collect/options.rt` (`BuildTarget::{X64Linux, Aarch64Linux, Aarch64Darwin}`) and `compiler/driver/src/outputs.rt`
  - `compiler/backend/{x86,arm64,codegen/baseline,codegen/arm64_baseline,runtime,abi/tables,object,link}`
  - `library/std/src/os/{linux,darwin}.rt`, `library/std/src/fs/status.rt` (144B x86-64 Linux, 144B Darwin with distinct offsets, 128B AArch64 Linux), and `library/std/src/collections/hash_table/window.rt` (only `std` SIMD usage)

Keep public commits, issues, and docs free of host-specific IPs, credentials, cloud details, or local machine paths. Never push PRs to upstream `anthropics/rattle`; fork work targets `wcygan/rattle` (`origin`) only.
