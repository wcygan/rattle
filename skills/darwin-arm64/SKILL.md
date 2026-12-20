---
name: darwin-arm64
description: Build, run, debug, and verify native aarch64-apple-darwin Rattle binaries using rattle-darwin, darwin-dev.sh, arm64_baseline, runtime/darwin, and arm64-diff-test.sh. Use for macOS Apple Silicon backend, runtime, ABI, or self-hosting work.
license: Apache-2.0
---

# Developing & Debugging Native `aarch64-apple-darwin` Rattle

Rattle's fork (`wcygan/rattle`) runs a native Apple Silicon `rattle-darwin` compiler and single-pass `arm64_baseline` backend (`--unproved`, targeting `MH_OBJECT` + `/usr/bin/ld -lSystem`). For general Rattle/AnTT syntax and proof rules, read [skills/rattle/SKILL.md](../rattle/SKILL.md) and [skills/antt/SKILL.md](../antt/SKILL.md) first.

## 1. Fast Local Apple Silicon Workflow (Zero SSH)

```bash
# Direct native compiler binary (ad-hoc signed Mach-O arm64)
./rattle/build/rattle-darwin --help
./rattle/build/rattle-darwin check path/to/file.rt

# One-command wrapper (force zero-SSH local mode)
RATTLE_REMOTE_HOST="" ./rattle/scripts/darwin-dev.sh check path/to/file.rt
RATTLE_REMOTE_HOST="" ./rattle/scripts/darwin-dev.sh prove path/to/file.rt
RATTLE_REMOTE_HOST="" ./rattle/scripts/darwin-dev.sh build path/to/file.rt
RATTLE_REMOTE_HOST="" ./rattle/scripts/darwin-dev.sh run   path/to/file.rt

# Differential micro-test suite (29 self-contained .rt tests, arm64 vs x86-64)
./rattle/scripts/arm64-diff-test.sh
```

Typical local Apple Silicon timings (`RATTLE_REMOTE_HOST=""`, warm binary):
- `check`: **~21–24 ms**
- `prove` (session prep): **~17 ms**
- `build`: **~63 ms**
- `run`: **~329 ms**

## 2. Architecture Map

| Area | Key Paths | Role |
|---|---|---|
| Target & CLI | `rattle/compiler/resolve/src/collect/options.rt`, `rattle/compiler/driver/src/outputs.rt`, `rattle/compiler/cli/darwin/` | `BuildTarget::Aarch64Darwin`, `--target <triple>`, `rattle-darwin` CLI |
| ARM64 Assembler | `rattle/compiler/backend/arm64/src/asm.rt` | 32-bit AArch64 encoder (ALU, atomics, FP, 128-bit wide, `SXTB`/`SXTH`/`SXTW`, `blr`/`br`, NEON) |
| Baseline Codegen | `rattle/compiler/backend/codegen/arm64_baseline/src/{lower,generic,layout,multi,atomics,floats,wide,syscalls,main}.rt` | Single-pass MIR → AArch64 Mach-O emitter (`proved = False`) |
| Mach-O & Runtime | `rattle/compiler/backend/object/src/macho.rt`, `rattle/compiler/backend/runtime/darwin/`, `rattle/compiler/backend/runtime/darwin_syscalls/` | `MH_OBJECT` writer, `darwin_link_args()`, 15 runtime ops, 302/302 `libSystem.B.dylib` `#[system_call]` shims |
| Darwin `std` | `rattle/library/std/src/os/darwin.rt`, `rattle/library/std/src/fs/status.rt`, `rattle/library/std/src/collections/hash_table/window.rt` | `errno`, `kqueue`/`kevent`, non-variadic `openat`/`fcntl`/`ioctl`, 144B Darwin `struct stat`, NEON/scalar window |
| `antt` Cache | `antt/crates/antt-process-sys/`, `antt/crates/antt-elab/src/artifact.rs` | In-memory `_dyld_get_image_header(0)` Mach-O `LC_UUID` caching (~30×–50× warm speedup) |
| Tooling | `rattle/scripts/darwin-dev.sh`, `rattle/scripts/arm64-diff-test.sh` | Local loop wrapper and 29-test differential runner |

## 3. Non-Negotiable Apple AAPCS64 Invariants

1. **Never read, write, or spill `x18`/`w18`** (Apple-reserved platform register).
2. **`sp` 16-byte aligned at all times** when dereferencing `sp`.
3. **16 KiB `PAGE_SIZE`** (`16384`, shift `14`) everywhere page rounding or guard pages are computed.
4. **Variadic C args go on the stack** (8-byte slots) — use non-variadic wrappers for `open`/`openat`/`fcntl`/`ioctl`/`sysctl`.
5. **Leading `_` symbol prefix** centralized in the Mach-O emitter / symbol table layer.
6. **TLS via callee-saved `x28`** (never write `tpidrro_el0`); save/restore across foreign/`Starter::Libc` boundaries.
7. **Witness-table pointer via `x17`** (mirrors x86-64 `r10`, never `x18`).
8. **Caller zero-/sign-extends narrow int args** (`i8`/`u8`/`i16`/`u16` → 32-bit) when calling `libSystem.B.dylib`.
9. **Zero raw `svc #0x80`** — all Darwin kernel calls route through stable `libSystem.B.dylib` symbols.

## 4. 5-Step Apple Silicon Verification Gate

Run all five checks on every new linked Darwin executable before landing:

```bash
otool -hv <bin>                                    # 64-bit ARM64 MH_EXECUTE PIE
otool -r <obj>                                     # ARM64_RELOC_{BRANCH26,PAGE21,PAGEOFF12}
otool -tv <bin> | grep -cE '\b[xw]18\b'            # Must be 0
xcrun dyld_info -fixups -exports <bin>             # Clean libSystem binds & exports
codesign --verify --strict --verbose=2 <bin>       # Valid ad-hoc signature
```

## 5. `arm64_baseline` Debugging Playbook

- **Prefer 20s differential micro-tests over debugging a 35+ MB binary blind.** Run `./rattle/scripts/arm64-diff-test.sh` and **always pass `core..std` `.rtb`s alongside `${name}.rtb`** to `arm64_compile` so `TypeRegistry` has `library/` struct/enum definitions (omitting them creates false 8-byte tuple/layout truncation bugs).
- **Use `--dump-names` for stripped symbol hashes.** `arm64_baseline/src/main.rt` supports `--dump-names` to dump `ItemId -> symbol name` mappings for resolving `rt_<hex>` hashes from `lldb` backtraces.
- **Always use timeouts on `lldb`** (e.g., `perl -e 'alarm 15; exec @ARGV' lldb -b ...`) so hung targets never stall an agent.
- **Key solved ABI pitfalls to check first when chasing new bugs:**
  - `def.header` fallback: imported `core..std` functions have `def.source == None` and `def.header == Some(...)` — `fn_open_params`, `fn_open_results`, and `fn_sret_results` must populate from both.
  - 64-bit sign-extension forms: `SXTB`/`SXTH`/`SXTW` must emit **`sf=1, N=1`** (`0x8040_0000` for `SXTB`/`SXTH`), never the 32-bit `w` form that zeros bits 32..63.
  - Narrow-int ops: sign/zero-extend inputs before `Eq`/`Ne`/`Lt`/`Le`/`Gt`/`Ge`, `Div`/`Rem`, `Add`/`Sub(Saturating)`, and `Rvalue::Cast` (`from_ty` then `to_ty`).
  - Shared trait methods: emit `_rt_mbind_*` thunks to prepend `mir::Method::arguments` onto `x17` when a higher-`gp` method is referenced from a lower-`gp` impl.
  - `Rvalue::Intrinsic(Intrinsic::Repeat)`: materialize full `[elem; N]` buffers directly into `local` (needed by `SmallVec::one`).
  - Runtime `Term::Impl` wrapping and `emit_dynamic_field_offset`: compute dynamic `OwnedTerm::Named` and `[T; N]` sizes, preserve `impl_part_syms` across chained `Term::Part`, and clamp `align >= 1` before `sub 1; and -align`.
  - Intra-object calls must always emit `ARM64_RELOC_BRANCH26` so `/usr/bin/ld -dead_strip` stays valid; relocated statics belong in `__DATA,__data`, not `__TEXT,__const`.

## 6. Proof Integrity & Hygiene

- Never weaken contracts, add `sorry`/`admit`, or bypass checks. Explicitly mark unproved v1 Darwin backends `proved = False` / `unproved_object(...)`.
- Never push upstream to `anthropics/rattle`; fork work targets `wcygan/rattle` (`origin`) only.
- Keep public docs, commits, and PRs free of host-specific IPs, credentials, cloud details, or local machine paths.
