# Native macOS AArch64 Checkpoint (2026-12-19)

Checkpoint record for `wcygan/rattle` `main` at **`b01047b92`** (PRs `#16`–`#41` squash-merged on the fork).

---

## What This Means for Us

1. **100% local Apple Silicon dev loop (zero SSH, zero remote host):**
   `./rattle/build/rattle-darwin` and `RATTLE_REMOTE_HOST="" ./rattle/scripts/darwin-dev.sh {check,prove,build,run}` run natively on macOS in **~17–330 ms** with valid ad-hoc `codesign`, clean `dyld_info` fixups, and zero `x18`/`w18` instructions.
2. **Real `std` parity on Apple Silicon:**
   All **29/29** differential micro-tests in [`rattle/scripts/arm64-diff-test.sh`](../rattle/scripts/arm64-diff-test.sh) match x86-64 `rattle-new` (`Vec`, `HashMap` w/ resize, `Box`, `Arc`, `Mutex`, `UnsafeCell`, `Option::take`, nested generic structs/enums, ZSTs, `sret`, closures, narrow `u8`/`i8`/`i16`/`u128` ops, `String`, `format!`, `println!`). Earlier Wave 1–6 benchmarks also run native HTTP/1.1 (`std::net`) faster than Python 3.13 on Apple Silicon.
3. **Fast warm verification:**
   `antt` reads Mach-O `LC_UUID` directly from `dyld`'s in-memory header (`_dyld_get_image_header(0)`), unlocking **~30×–50×** warm cache speedups on macOS while keeping `#![forbid(unsafe_code)]` in `antt-elab`.
4. **Hardened parser with proofs intact:**
   All 3 verified-parser specification bugs reported in [modulovalue.com/blog/bugs-in-a-verified-parser](https://modulovalue.com/blog/bugs-in-a-verified-parser/) are fixed with full AnTT proofs passing (`//compiler/syntax:syntax` theorem check + 51/51 regression tests).

---

## Measured Local Timings (`RATTLE_REMOTE_HOST=""`, Apple Silicon)

| Command | Input | Exit | Wall Time | Output |
|---|---|---:|---:|---|
| `check` | `fn main() {}` | `0` | **23.5 ms** | `ok: checked ... (1 MIR batch(es))` |
| `check` | `fn f(x: i32) -> i32 { x + 1 }` | `0` | **22.9 ms** | `ok: checked ... (1 MIR batch(es))` |
| `check` | `struct S<T> { x: T }` | `0` | **21.8 ms** | `ok: checked ... (1 MIR batch(es))` |
| `check` | `const X: u8 = 1 + 2;` | `0` | **21.7 ms** | `ok: checked ... (1 MIR batch(es))` |
| `check` | `fn foo() -> i32 { true }` | `1` | **20.9 ms** | `error: true: Types("expected \`i32\`, found \`bool\`")` |
| `prove` | `fn main() {}` | `0` | **17.3 ms** | `note: run \`antt check\` on the generated \`.antt\` obligations...` |
| `build` | `fn main() {}` | `0` | **63.2 ms** | Linked native arm64 Mach-O |
| `run` | `fn main() {}` | `0` | **329.0 ms** | Executed native arm64 binary |

### Earlier Native HTTP/1.1 Benchmark (PR `#20`, Apple Silicon vs Python 3.13.18)

| Workload | Rattle (`arm64`) | Python 3.13.18 | Speedup |
|---|---:|---:|---:|
| Keep-alive (10k reqs) | **146.61 ms** | 173.79 ms | **1.19×** |
| New connection (1k reqs) | **52.32 ms** | 59.82 ms | **1.14×** |

---

## Verification Gate Results

- **`file rattle/build/rattle-darwin`:** `Mach-O 64-bit executable arm64`
- **`otool -hv`:** `MH_MAGIC_64 ARM64 ALL EXECUTE ... NOUNDEFS DYLDLINK TWOLEVEL PIE`
- **`otool -tv | grep -cE '\b[xw]18\b'`:** `0`
- **`xcrun dyld_info -fixups`:** clean `libSystem` binds in `__DATA_CONST,__got`
- **`codesign --verify --strict --verbose=2`:** `valid on disk`, `satisfies its Designated Requirement`
- **`rattle/scripts/arm64-diff-test.sh`:** **29/29 PASS** (all match x86-64)
- **Parser proofs (`PR #39`):** `//compiler/syntax:syntax` theorem check **PASS** (66s, 0 open goals), typing check **PASS** (1s), `//compiler/syntax/tests:syntax_tests_run` **51/51 PASS**

---

## Merged PR Ledger (`wcygan/rattle`, `#16`–`#41`)

| PR | Scope |
|---|---|
| **#16** | `BuildTarget::{Aarch64Linux, Aarch64Darwin}`, `Encode`/`Decode` + AnTT proofs, `Session::target` |
| **#17** | `Arm64Reloc` (`Branch26`, `Page21`, `PageOff12`), 4 KiB / 16 KiB page constants & rounding |
| **#18** | `tools/arm64-darwin` prototype (30/30 native binaries + `crc32c.rt`) |
| **#19** | `compiler/backend/object/src/macho.rt` (`MH_OBJECT` writer + `darwin_link_args()`) |
| **#20** | Darwin socket/timer relocations, native HTTP/1.1 server/client benchmark vs Python 3.13.18 |
| **#21** | `compiler/backend/arm64/` + `compiler/backend/codegen/arm64_baseline/` (`proved = False`) |
| **#22** | `compiler/backend/runtime/darwin/` (all 15 `object::Runtime` ops + `Starter::Libc` over `libSystem.B.dylib`) |
| **#23** | `library/std/src/os/darwin.rt`, `Metadata::of_darwin` (144B Darwin `struct stat`), scalar `window.rt` |
| **#24** | Complete `std::os::darwin` (`errno_to_kind`, `kqueue`/`kevent`, non-variadic `openat`/`fcntl`/`ioctl`, `sockaddr_in`, clocks) |
| **#25** | Unified `arm64_baseline` + `runtime/darwin` (`--with-runtime`, `_rattle_main`) + 16-lane NEON SIMD |
| **#26** | `antt` in-memory `dyld` `_dyld_get_image_header(0)` Mach-O `LC_UUID` caching (28/28 tests, 0 clippy warnings) |
| **#27** | Initial `darwin_syscalls` C shim over `libSystem.B.dylib` (58 ops) |
| **#28** | 85 AArch64 ISA encodings (atomics, FP, 128-bit wide/bitops, `blr`/`br`, narrow signed loads) |
| **#29** | `compiler/cli/darwin/` (`rattle-darwin` CLI) + `rattle/scripts/darwin-dev.sh` |
| **#30** | Multi-section Mach-O, multi-crate `.rtb`, recursive aggregate/enum/`sret`/indirect-call lowering |
| **#31** | `#![targets("x86_64-linux", "aarch64-apple-darwin")]` across 9 `library/` + 51 `compiler/` crates |
| **#32** | Wired `{atomics,floats,syscalls,wide}.rt`; all 7 `library/*` `.rtb` crates cross-compile cleanly |
| **#33** | Complete `darwin_syscalls` covering 302/302 (100%) `#[system_call]` symbols (182 real impls + 130 `-ENOSYS` stubs) |
| **#34** | Emit `ARM64_RELOC_BRANCH26` for intra-object calls under `-dead_strip` (74/74 `.rtb` crates cross-compile) |
| **#35** | Callee-side generic witness-table ABI (`x17`), `x28` TLS statics in `__DATA,__bss`, relocated statics in `__DATA,__data` |
| **#36** | Wire `--target <triple>` through `cli` and `driver::Session::with_target` |
| **#37** | Call-site witness-table materialization in `x17`, dynamic layout/stride resolution, native generic `std` execution |
| **#38** | `def.header` ABI, 64-bit `SXTB`/`SXTH`, `_rt_mbind_*`, witness-table `[+24]`, narrow-int ops/casts + `arm64-diff-test.sh` (**29/29 PASS**) |
| **#39** | Fixed all 3 modulovalue verified-parser spec bugs with full AnTT proofs (**51/51 tests PASS**) |
| **#40** | Eliminated all self-host crashes across 11 repros (`t_const_add.rt` `RC=0`, dynamic `Term::Impl` parts, `[T; N]` arrays, `PLAN_ANTT` guard) |
| **#41** | Materialize `Rvalue::Intrinsic(Intrinsic::Repeat)` buffers (`SmallVec::one`), `--dump-names`, local `check`/`prove`/`build`/`run` `RC=0` |

---

## Remaining Follow-Up Backlog (Prioritized)

### 1. Self-Hosted `rattle-darwin` Edge Cases
- **`valid.rt`** (2-fn file: `fn f(x: i32) -> i32 { x + 1 }\nfn main() { let _ = f(1); }`): `error: Resolve(Internal)` at `2:1`.
- **`fs.rt`** (`struct S { x: u32 }\nfn f(s: S) -> u32 { s.x }`): `error: x: Types("\`u32\` has no visible field \`x\`")`.
- **`fab.rt`** (`fn f(a: bool, b: i32) -> i32 { b }`): hangs in `walk::preorder::Preorder::enter` → `Preorder::push` → `Option::replace`.

### 2. CLI Ergonomics (`rattle/compiler/cli/darwin/` & `rattle/scripts/darwin-dev.sh`)
- `prove` prepares proof sessions and guards `PLAN_ANTT` for `.antt` files, but does not yet emit `.antt` obligation files directly from `rattle-darwin`.
- `driver_bridge.rt` still calls `session.omit_library()`; add automatic discovery of prebuilt Darwin `core..std` `.o`/`.rti`/`.rtg` artifacts for multi-crate/std builds without manual `--interface` flags.
- Add `xcrun --show-sdk-path` fallback and `--syscalls` auto-discovery in the native branch of `darwin-dev.sh`.

### 3. Pre-Existing Proof Failure
- `rattle/library/std/src/os/darwin.rt:446` (`os-darwin-decode_readiness` / `os-darwin-impl-FcntlArgs-setfl`) fails `//library/std:std` theorem checking (discovered during PR `#39` verification; unrelated to syntax).

### 4. Eight Newly Verified Parser / Macro-Expansion Bugs (Reproduced on `rattle-new`)
From the read-only sweeps (`compiler/syntax/specs/` and `compiler/syntax/expand/`):
1. `Hints.antt:87` (`at_call`): rejects hinted macro items starting with `self::`, `super::`, `crate::`, or `::` (`#[allow(unused)] self::m! {}`).
2. `Hints.antt:45-54` (`at_real_name` / `at_mark`): rejects `#[rattlefmt::total]`, `partial`, `never_panics`, `unconfined`, `test`, `derive`, `global_allocator` as `unknown attribute`.
3. `Lookahead.antt:91-96` (`at_clause`): soft keywords (`always`, `canceled`, `panics_only_if`, `spec`, `total_if`) leak into `where T: spec {}`, `struct S<T> where T: spec {}`, `|| spec {}`, and nested `fn f<T>() where T: spec {}`.
4. `Grammar/Expressions.antt:174`: braced macro call followed by binary op fails in tail/stmt position (`m! {} + 1`; control `(m! {}) + 1` passes).
5. `Lookahead.antt:104-106` (`closure_is_second`): rejects `async #[inline] || 1` (`async || 1` passes).
6. `expand/src/splice/marks.rt:25`: hard-rejects contextual identifiers `panics_only_if` and `total_if` in macro arguments (`id!(total_if)`).
7. `expand/src/splice/marks.rt:26-30,64-69`: `takes_name` omits `:`, `->`, `::`, `+`, `&`, `const`, `dyn`, `impl`, `mut`, so `id!(fn f<T: spec>() -> u32 where T: spec { 1 });` fails.
8. `expand/src/antt_text.rt:155,170`: metavariable clause label `ensures $l { true }` rejected (verify against `docs/MACROS.md` whether intentional).

### 5. Longer-Term Phases (v1 Scope Deferred)
- **Phase 2 performance:** Register allocation, inlining, and peephole passes in `arm64_baseline` (much faster than porting the 257k-LOC x86-64 `optimizing/` backend).
- **Verified compilation (`IsCompiledFromDarwin`):** Formalize `arm64_baseline` + `runtime/darwin` + Mach-O `MH_OBJECT` invariants on top of `arm64-model/` (see [`macos-aarch64-blueprint.md`](macos-aarch64-blueprint.md#5-verified-macos-roadmap-bridging-arm64-model-to-refinement)).

---

## Overnight Hardening Checkpoint (2026-12-20, `darwin/self-host-and-syntax-fixes`)

Incremental update on branch `darwin/self-host-and-syntax-fixes` at **`0ec617e7a`** (preserving all earlier history above).

### 1. Verified Status
- **`rattle/scripts/arm64-selfhost-smoke.sh`:** **36/36 PASS** (34 probes + `codesign -v --strict` + `x18`/`w18 == 0`, ~5s).
- **`rattle/scripts/arm64-diff-test.sh`:** **29/29 ALL PASSED** against `x86_64-linux`.
- **Syntax proofs & tests:** `//compiler/syntax:syntax.dev` **0 errors** (`syntax passes its trial.`) and `//compiler/syntax/tests:syntax_tests_run` **PASSED**.
- **`darwin_syscalls` (`kqueue`/`kevent`):** added `_rattle_darwin_sys_kqueue` and `_rattle_darwin_sys_kevent` C shims (`sizeof(struct kevent) == 32`, `-mmacosx-version-min=14.0`, zero `x18`/`svc`); end-to-end TCP loopback echo + `kqueue`/`kevent` smoke test **PASS** with zero `ld: warning:`.
- **Darwin library auto-discovery:** added `rattle/scripts/populate-darwin-lib.sh` and `darwin-dev.sh` auto-discovery of `rattle/build/darwin-lib/`.

### 2. Root-Caused & Fixed `arm64_baseline` Correctness Bugs
- **Nested generic struct projection `cur_owned_args`** (`3f67ce517`, `6ce502cf0`) — fixed `Postorder::results` → `Schedule<T>`.
- **Nested `OwnedTerm::Named` enums** (`79bd6c3c6`) — fixed `BodyList::new` → `Option<Later<'a, T>>` (`const Z = X + Y` / `const fn` `SIGSEGV`).
- **Dynamic `site_off` composite impl witness table args** (`c519f5f0e`) — fixed `Answers<T>::get` → `Vec<(u32, T)>` (`const X[0]` infinite loop).
- **`variant_discriminant` 0-based index** (`0ec617e7a`) — fixed `Ordering::Less=-1/Equal=0/Greater=1` mismatch vs `Statement::Switch` (`&mut` reborrow hang, `Wrapper<T>::into_inner` panic, `match_line` panic).
- **`elem_stride_bytes` `Ty::Term(*elem_term_idx)`** (`0ec617e7a`) — fixed `[Option<ItemId>; 16]` stride-256 stack smash in `any_is_private` (non-exhaustive `match` `SIGSEGV`).
- **`vec_elem_and_size` + dynamic `VectorOp::{Swizzle, GetLane, SetLane}`** (`541806279`).
- **`layout.rt` / `generic.rt` SIMD power-of-two align, `arg_consts`, structural `type_id`** (`54a035c9f`).

### 3. Parser / Macro Bugs #1–#8 Status
- **#1, #2, #3, #5:** fixed & formally proved.
- **#6, #7:** fixed (PR `#42`).
- **#8:** fixed (code landed, Bazel verify pending).
- **#4 (`m! {} + 1`):** remains spec-level.

### 4. Remaining Follow-Ups
- `#254 #4` (`emit_dynamic_impl_part_named`), `#257 #3` (`FunctionRef::Function` `is_sret`), and `#257 #4` (`Intrinsic::Transmute`, caused `hash_with` regression when batched).
- `emit_measure_from` dynamic composite (`Shards::extend` `Filling`).
- `const_tuple_field` (`Undeclared(generated_*)`).
- `expand/` Bazel verify on Linux.
