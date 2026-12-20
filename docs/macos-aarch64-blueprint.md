# Native macOS AArch64 (`aarch64-apple-darwin`) Blueprint

Engineering blueprint for adding `BuildTarget::Aarch64Darwin` (`aarch64-apple-darwin`) to Rattle on Apple Silicon macOS. Every file path and line reference in this document was verified against this repository tree.

> **Scope & Status:** All 6 roadmap PRs (`PR-1` through `PR-6`) plus the native Apple Silicon `rattle-darwin` compiler and 29/29 differential test suite are **merged** on `wcygan/rattle` (`main` at `b01047b92`, PRs `#16`–`#41`). See [`darwin-checkpoint-2026-12-19.md`](darwin-checkpoint-2026-12-19.md) for measured timings, verification gates, and remaining follow-ups. For the complementary AArch64 Linux ELF design, see [`aarch64-port-blueprint.md`](aarch64-port-blueprint.md).

---

## 1. Target Enum & Driver Plumbing

Rattle currently recognizes a single target, `BuildTarget::X64Linux` (`"x86_64-linux"`). Adding `BuildTarget::Aarch64Darwin` (`"aarch64-apple-darwin"`) requires coordinated updates across `resolve`, `driver`, and the `#![targets(...)]` declarations in compiler crates.

### 1.1 `resolve` Crate & AnTT Specs

| File | Lines | Current Code / Responsibility | Change for `Aarch64Darwin` |
|---|---|---|---|
| `rattle/compiler/resolve/src/collect/options.rt` | 50–54 | `Edition::default_targets` returns `vec![BuildTarget::X64Linux]` | Keep `X64Linux` as the `Year2026` default so existing crates do not silently claim new targets (comment at line 49). |
| `rattle/compiler/resolve/src/collect/options.rt` | 167–184 | `pub enum BuildTarget { X64Linux }`, `named("x86_64-linux")`, `name()` | Add `Aarch64Darwin` variant mapping `"aarch64-apple-darwin"` (and reserve `Aarch64Linux` if landing together). |
| `rattle/compiler/resolve/src/collect/options.rt` | 335–353 | `targets()` enforces that every dependency supports all targets requested by its dependent | Unchanged; automatically gates Darwin builds once dependencies declare the target. |
| `rattle/compiler/resolve/src/collect/options.rt` | 395–414 | `written_targets()` parses `#![targets(...)]`, deduplicates, and sorts via `Ord` | Unchanged; `targets.sort()` stays deterministic once `Aarch64Darwin` is appended to the enum. |
| `rattle/compiler/resolve/src/collect/options.rt` | 416–433 | `impl Encode for BuildTarget` encodes `X64Linux => 0u8` and decodes `0` | Assign tag `2u8` (leaving `1u8` reserved for `Aarch64Linux` or coordinating tags in one PR). |
| `rattle/compiler/resolve/src/definitions.rt` | 38, 56, 115 | Stores `targets: Vec<BuildTarget>` and exposes `pub fn targets(&self)` | No structural change required. |
| `rattle/compiler/resolve/src/interface.rt` | 21, 49, 81, 316 | Serializes `targets: List<BuildTarget>` in crate interfaces | Re-serializes automatically with the updated `Encode` impl and format spec. |
| `rattle/compiler/resolve/src/error.rt` | 118, 387 | `Error::DependencyLacksTarget(BuildTarget)` | Automatically formats via `BuildTarget::name()`. |
| `rattle/compiler/resolve/src/lib.rt` | 35 | `pub use crate::collect::options::{BuildTarget, Extension};` | Unchanged. |
| `rattle/compiler/resolve/specs/Formats/CollectOptionsBuildTarget.antt` | 10–11 | `format = one_of [ return BuildTarget.X64Linux ]` | Extend `one_of` list with `return BuildTarget.Aarch64Darwin` matching `Encode` discriminants. |
| `rattle/compiler/resolve/proofs/Answers/Collect/Options.antt` | 10–27 | Encode/decode round-trip proofs for `BuildTarget` | Re-run/update proofs for the extended `one_of` format. |
| `rattle/compiler/resolve/specs/Allows.antt` | 29–32 | Allowlist entries for `BuildTarget` derived traits | Unchanged. |
| `rattle/compiler/resolve/tests/src/errors.rt` | 392 | Asserts `Error::DependencyLacksTarget(BuildTarget::X64Linux)` | Keep existing test; add a parallel test for `Aarch64Darwin`. |

### 1.2 `driver` Crate

| File | Lines | Current Code / Responsibility | Change for `Aarch64Darwin` |
|---|---|---|---|
| `rattle/compiler/driver/src/outputs.rt` | 37, 44 | `const TARGET: BuildTarget = BuildTarget::X64Linux;` | Replace module-level constant with a `target: BuildTarget` field on `Session` (or compilation config), defaulted to `X64Linux` and selectable via CLI flag (`--target`). |
| `rattle/compiler/driver/src/outputs.rt` | 412–419 | `lay_out()` checks `targets().contains(&TARGET)` and returns `Error::UnsupportedTarget(TARGET)` | Check against the active session target instead of the hardcoded constant. |
| `rattle/compiler/driver/src/error.rt` | 71 | `UnsupportedTarget(resolve::BuildTarget)` | Unchanged. |

### 1.3 `#![targets(...)]` Rollout

A repository-wide search for `#![targets("x86_64-linux")]` reports:

- **`rattle/compiler/`**: **245** files carry `#![targets("x86_64-linux")]`.
- **`rattle/library/`**: **0** files currently carry `#![targets("x86_64-linux")]` (so `std` does not yet block target expansion at the `#![targets(...)]` attribute layer, though its OS bindings in `src/os/linux.rt` and `src/fs/status.rt` are Linux-specific; see §4).

Because `targets()` (`rattle/compiler/resolve/src/collect/options.rt:345-351`) requires every dependency to support every target declared by a crate, update `#![targets(...)]` bottom-up:

1. Target-independent compiler crates (`base`, `encoding`, `syntax`, `types`, `typeck`, `borrowck`, `mir`, `lower`, `resolve`, `pool`, `limits`, `known`, `engine`, `proving`, `traits`, `elaborate`).
2. Backend IR/common crates (`object`, `abi/layout`, `abi/tables`, `passes/*`).
3. New Darwin-capable backend crates (`arm64/*`, `codegen/arm64_baseline`, Mach-O emitter in `object`/`link`, `libSystem`-backed `runtime`).
4. Keep x86-64/ELF-only crates (`backend/x86/*`, `backend/link/src/elf*`, `backend/refinement/x86/*`) restricted to `#![targets("x86_64-linux")]`.

---

## 2. Apple AAPCS64 ABI Deltas vs AArch64 Linux

Apple Silicon macOS follows AAPCS64 with several mandatory platform divergences. Violations cause immediate runtime traps or silent corruption against `libSystem.B.dylib`.

| Concern | AArch64 Linux (SysV AAPCS64) | macOS Apple Silicon (Apple AAPCS64) | Impact on Rattle |
|---|---|---|---|
| Platform register `x18` | Generally available (kernel optional) | **Strictly reserved** by Apple's ABI; must never be read, written, or spilled to | Exclude `x18` from the AArch64 register allocator and from all runtime/prologue/epilogue sequences. |
| Stack pointer (`sp`) alignment | 16-byte aligned at public interfaces | **16-byte aligned at all times** when dereferencing `sp` (hardware fault on misalignment) | Ensure every frame size and outgoing argument area rounds up to a multiple of 16 bytes; replace x86-64 `And Rsp, -16` in `start_hosted` (`rattle/compiler/backend/runtime/src/thread.rt:85`) with explicit 16-byte frame allocation. |
| `PAGE_SIZE` | Typically 4 KiB (`4096`, shift `12`) | **16 KiB (`16384`, shift `14`)** on Apple Silicon | Parameterize page constants instead of hardcoding `4096` / `12`: see `rattle/compiler/backend/runtime/src/pages.rt:199-214`, `rattle/compiler/backend/runtime/src/lib.rt:130`, `rattle/compiler/backend/runtime/src/launch.rt:190`, and `rattle/compiler/backend/link/src/section.rt:14,17,124,160,202,217,272,371-373`. |
| Variadic arguments | Passed in `x0`–`x7` / `v0`–`v7` like fixed args | **All unnamed/variadic arguments are passed on the stack**, 8-byte slot aligned | Critical when calling variadic `libSystem` functions (`open`, `openat`, `fcntl`, `ioctl`, `sysctl`)! Use non-variadic wrappers or place unnamed args on the stack rather than in `x0`–`x7`. |
| Symbol name mangling | No leading underscore (`main`, `write`) | **Leading `_` prefix** on all C/ABI symbols (`_main`, `_write`, `_mmap`, `_pthread_create`) | Centralize prefixing in the Mach-O emitter / symbol table layer so MIR `Symbol` IDs stay platform-neutral. |
| Thread-local storage (TLS) | `r14` GPR delta on x86-64 (`thread.rt:156,349-369`); `tpidr_el0` on AArch64 Linux | **`tpidrro_el0` is read-only & owned by `libSystem`**; use `x28` (callee-saved GPR) for Rattle-internal TLS delta or `pthread_key_t` (`pthread_getspecific` / `pthread_setspecific`) when interleaving with C callbacks | Keep `x28` as Rattle's fast TLS base delta register inside pure-Rattle code (matching x86-64's `r14` convention at `rattle/compiler/backend/runtime/src/thread.rt:156,349-369`). Save/restore `x28` across `Starter::Libc` / foreign boundaries, or spill via a single `pthread_key_t` slot for threads created by `libSystem`. |
| Narrow integer arguments | Callee/caller assumptions vary | Caller must sign-/zero-extend `i8`/`u8`/`i16`/`u16` arguments to 32 bits before calling C | Emit explicit `sxtb`/`uxtb`/`sxth`/`uxth` when crossing into `libSystem.B.dylib`. |

---

## 3. Object & Linker Architecture

### 3.1 Existing Backend Object & Linker Coupling

- **`rattle/compiler/backend/object/src/relocation.rt:20-39`** defines `pub enum Field` with x86-64-only variants: `Near`, `Address(u8)`, `NearOrStub(u32)`, `AddressOrStub(u32)`, `FarLow`, `FarHigh`, `WordLow`, `WordHigh`. AArch64 Mach-O requires three relocation kinds:
  - `ARM64_RELOC_BRANCH26` (26-bit PC-relative word offset for `bl` / `b`),
  - `ARM64_RELOC_PAGE21` (`adrp` 21-bit page-relative offset),
  - `ARM64_RELOC_PAGEOFF12` (`add`/`ldr`/`str` 12-bit offset within page).
- **`rattle/compiler/backend/object/src/symbol.rt:17-60`** defines platform-neutral `Symbol` and `Runtime` enums (`Start`, `Overflow`, `Panic`, `MapPages`, `UnmapPages`, `RemapPages`, `Spawn`, `Wait`, `Wake`, `Copy`, `Fill`, `Compare`, `Remainder`, `Settings`, `SystemCall`). These can be reused directly on Darwin.
- **`rattle/compiler/backend/link/src/lib.rt:72-116`** and **`rattle/compiler/backend/link/src/elf.rt:1-189`** (plus `rattle/compiler/backend/link/src/elf/format.rt:11-60`) hardcode static-PIE ELF-64 emission (`ET_DYN`, `EM_X86_64 = 62`, `PT_LOAD`, `PT_DYNAMIC`, `PT_NOTE`, `PT_GNU_STACK`, `R_X86_64_RELATIVE`, 4096-byte pages).

### 3.2 `MH_OBJECT` + `/usr/bin/ld` (v1) vs Direct `MH_EXECUTE` + `LC_CODE_SIGNATURE`

| Dimension | `MH_OBJECT` + `/usr/bin/ld` (`Starter::Libc`) — **Recommended v1** | Direct `MH_EXECUTE` + `LC_CODE_SIGNATURE` |
|---|---|---|
| Kernel execution requirement | `/usr/bin/ld` automatically attaches a valid ad-hoc `LC_CODE_SIGNATURE` and dyld fixups (`LC_DYLD_CHAINED_FIXUPS` / `LC_DYLD_EXPORTS_TRIE`). | Apple Silicon **refuses to `execve`** unsigned Mach-O binaries (`SIGKILL` / `Code Signature Invalid`). Rattle would have to implement full SHA-256 `CodeDirectory` hashing over every 4 KiB code page plus `SuperBlob` serialization. |
| `libSystem.B.dylib` binding | Standard `-lSystem -syslibroot "$(xcrun --show-sdk-path)" -platform_version macos 15.0 15.0` flags handle stubs, GOT, symbol rebasing, and SDK versioning. | Requires hand-emitting `LC_LOAD_DYLINKER`, `LC_LOAD_DYLIB`, `LC_MAIN`, `LC_DYLD_CHAINED_FIXUPS`, and PLT/auth stubs. |
| Implementation size | Small, self-contained emitter: `mach_header_64`, `LC_SEGMENT_64` (`__TEXT,__text`, optional `__TEXT,__cstring`, `__DATA,__data`/`__bss`), `LC_BUILD_VERSION`, `LC_SYMTAB`, `relocation_info`. | Large, brittle, coupled to macOS SDK / dyld version changes. |
| Proof/trust boundary | Matches the existing `Starter::Libc` unproved hosted path. | Only needed if targeting zero-external-linker reproducible builds in a later milestone. |

**Decision:** Emit 64-bit relocatable Mach-O objects (`MH_OBJECT`, `magic = 0xfeedfacf`, `cputype = 0x0100000c`) and invoke `/usr/bin/ld` for v1 linking against `libSystem.B.dylib`.

> **v2 Zero-External-Linker Roadmap:** Keeping `MH_OBJECT` + `/usr/bin/ld` as v1 avoids coupling early milestones to dyld internals. A future v2 zero-external-linker path can emit 16 KiB-paged `MH_EXECUTE` binaries directly with `LC_DYLD_CHAINED_FIXUPS` (`DYLD_CHAINED_PTR_64_OFFSET`) for rebase/bind slots and preserve an ad-hoc `codesign -s -` signature step (or native `LC_CODE_SIGNATURE` SHA-256 `CodeDirectory` hashing over 4 KiB code pages) so Apple Silicon accepts `execve` without invoking `/usr/bin/ld`.

### 3.2.1 Native Apple Silicon Verification Gate

Every final linked Darwin executable produced by the port must pass the following local Apple Silicon checks before landing:

- `otool -hv <bin>` — confirm 64-bit `ARM64` `MH_EXECUTE` header.
- `otool -r <obj>` (on intermediate `.o` files) — confirm expected `ARM64_RELOC_{BRANCH26,PAGE21,PAGEOFF12}` relocations.
- `otool -tv <bin>` — verify zero uses of reserved `x18`/`w18` and 16-byte `sp` alignment at frame adjustments and calls.
- `xcrun dyld_info -fixups -exports <bin>` — confirm clean dyld fixups and export trie entries.
- `codesign --verify --strict --verbose=2 <bin>` — confirm valid ad-hoc code signature accepted by the kernel.

### 3.3 Integration Points with `Starter::Libc`

Rattle already models a libc-started runtime:

1. **`rattle/compiler/backend/runtime/src/lib.rt:58-61`** defines `pub enum Starter { Linux, Libc }`.
2. **`rattle/compiler/backend/runtime/src/lib.rt:95-126`** provides `pub fn unproved_object(...)`, dispatching `Starter::Libc` to `thread::start_hosted(...)` (`rattle/compiler/backend/runtime/src/thread.rt:74-92`).
3. **`rattle/compiler/backend/codegen/src/program.rt:121-158`** implements `link_hosted` / `link_with_libc`, calling `unproved_runtime(entry, Starter::Libc, &calls, fills, limits, config, reserve)` at line 148, which delegates to `runtime::unproved_object(...)` at line 313.
4. **`rattle/compiler/backend/abi/ffi/hosted/src/lib.rt:1-30`** notes that the hosted FFI crate already delegates process and thread startup to libc and carries no refinement theorem.

On Darwin, `start_hosted` adapts cleanly: C's `main(int argc, char **argv, char **envp)` arrives with `w0 = argc`, `x1 = argv`, `x2 = envp` (and a guaranteed 16-byte aligned `sp`), which can be recorded into `_input_bounds` (`rattle/compiler/backend/runtime/src/inputs.rt:23-43`) before calling Rattle's `main` and returning its `u8` exit code in `w0` (or calling `_exit`).

---

## 4. Runtime & `library/std/` Darwin Port

### 4.1 Why Raw Darwin `svc #0x80` Is Unsafe

Unlike Linux, where the kernel syscall table and numbers are a frozen ABI, **Apple does not guarantee syscall number or argument stability on XNU**. Calling `svc #0x80` directly bypasses `libSystem.B.dylib`, breaks across macOS point releases, misses dyld/libpthread thread state bookkeeping, and loses automatic `errno` translation and ABI wrappers. On `aarch64-apple-darwin`, **every** kernel interaction in Rattle's runtime and `std` must go through stable `libSystem.B.dylib` entry points.

### 4.2 Mapping All 15 Linux Runtime Syscalls

`rattle/compiler/backend/runtime/src/linux.rt:15-43` defines all 15 syscalls used by the runtime:

| # | Linux Constant (`linux.rt`) | x86-64 # | Line | Darwin `libSystem.B.dylib` Replacement | Key Behavioral Delta |
|---|---|---|---|---|---|
| 1 | `SYS_MMAP` | 9 | 15 | `_mmap(addr, len, prot, flags, fd, off)` | `MAP_ANONYMOUS` is `MAP_ANON` (`0x1000`); `len` rounds to **16 KiB** pages. |
| 2 | `SYS_MUNMAP` | 11 | 17 | `_munmap(addr, len)` | Returns `0` / `-1` with `errno` via `___error()` instead of `-errno`. |
| 3 | `SYS_RT_SIGACTION` | 13 | 19 | `_sigaction(sig, act, oact)` | Darwin `struct sigaction` layout differs (16 bytes vs Linux 32 bytes in `lib.rt:233-239`). |
| 4 | `SYS_RT_SIGPROCMASK` | 14 | 21 | `_sigprocmask` / `_pthread_sigmask` | `launch.rt:197-200` uses an invalid op to probe the stack guard; replace with `pthread_get_stackaddr_np` / `pthread_get_stacksize_np` on Darwin. |
| 5 | `SYS_SCHED_YIELD` | 24 | 23 | `_sched_yield()` | Direct 1:1 replacement. |
| 6 | `SYS_MREMAP` | 25 | 25 | **No equivalent on Darwin** | Emulate in `pages::remap` (`pages.rt:127-161`) via `_mmap` + `_memcpy` + `_munmap`, or return `null` (which `pages::remap`'s contract already permits at line 125). |
| 7 | `SYS_MADVISE` | 28 | 27 | `_madvise(addr, len, advice)` | Advisory only (`MADV_FREE` / `MADV_FREE_REUSABLE`); no Linux THP (`MADV_HUGEPAGE`/`MADV_NOHUGEPAGE` at `pages.rt:34-36`). |
| 8 | `SYS_CLONE` | 56 | 29 | `_pthread_create` + `_pthread_attr_setstacksize` | Do **not** use raw `clone`/`bsdthread_create`. Let `libpthread` allocate and register thread stacks and TSD (`thread.rt:215-266`). |
| 9 | `SYS_EXIT` | 60 | 31 | `_pthread_exit(NULL)` | Terminates only the calling thread (used in `end_child`, `thread.rt:337`). |
| 10 | `SYS_GETRLIMIT` | 97 | 33 | `_getrlimit(RLIMIT_STACK, rlp)` | `RLIMIT_STACK` is `3` on Darwin too, but `struct rlimit` should use SDK headers/constants. |
| 11 | `SYS_SYSINFO` | 99 | 35 | `_sysctlbyname("hw.memsize", ...)` | No `sysinfo` syscall on Darwin (`launch.rt:101-107`). |
| 12 | `SYS_FUTEX` | 202 | 37 | `__ulock_wait`/`__ulock_wake` (or `os_unfair_lock` / `pthread_cond_timedwait`) | See §4.3 below (`futex.rt:19-96`). |
| 13 | `SYS_CLOCK_GETTIME` | 228 | 39 | `_clock_gettime` / `_mach_absolute_time` | Replaces Linux vDSO lookup in `vdso.rt:74-116,151-263`. |
| 14 | `SYS_EXIT_GROUP` | 231 | 41 | `__exit(status)` (or return from C `main`) | Terminates process immediately without flushing unexpected handlers (`thread.rt:164`). |
| 15 | `SYS_PWRITEV2` | 328 | 43 | `_write(STDERR_FILENO, buf, len)` | Used solely by panic reporting (`report.rt:23-40`). |

### 4.3 Key `runtime` and `library/std/` Subsystem Deltas

1. **Clocks (`vdso.rt`):**
   - `rattle/compiler/backend/runtime/src/vdso.rt:74-116` parses `AT_SYSINFO_EHDR` (`0x464c_457f`, `EM_X86_64 = 62`) from the Linux auxiliary vector to locate `__vdso_clock_gettime` (`vdso.rt:151-162,237-263`).
   - Darwin has no ELF vDSO. Call `_clock_gettime` directly (implemented in userspace commpage by `libSystem`), or `_mach_absolute_time()` scaled with `_mach_timebase_info()` for high-resolution monotonic timing.

2. **Futex / Parking (`futex.rt`):**
   - `rattle/compiler/backend/runtime/src/futex.rt:19-26,30-59,77-96` implements `wait` and `wake` using `FUTEX_WAIT_PRIVATE` (128) and `FUTEX_WAKE_PRIVATE` (129).
   - Darwin provides:
     - **Option A (fastest, matches `std` semantics closely):** `__ulock_wait` / `__ulock_wait2` / `__ulock_wake` (private-ish `libSystem` symbols used by Rust `std`, Go, and libc++ — note Apple does not formally stabilize them in SDK headers).
     - **Option B (100% public SDK API, recommended for v1):** `os_unfair_lock` for short mutual exclusion and a hashed wait table of `pthread_mutex_t` + `pthread_cond_t` (`pthread_cond_timedwait_relative_np`) for `Runtime::Wait`/`Runtime::Wake`.

3. **I/O Multiplexing (`library/std/src/os/linux.rt`):**
   - `rattle/library/std/src/os/linux.rt` exposes Linux `epoll_create` (line 2020), `epoll_create1` (line 2036), `epoll_wait` (line 2153), `poll` (line 5499), and `ppoll` (line 5519).
   - Darwin omits `epoll_*` and `ppoll`. Map `epoll_*` abstractions to `kqueue()` + `kevent()` (or `kevent64()`), and use `poll()` (or `kqueue` timers) in place of `ppoll`.

4. **`struct stat` Layout (`library/std/src/fs/status.rt`):**
   - `rattle/library/std/src/fs/status.rt:12-13` hardcodes `STATUS_BYTES = 144` for **x86-64 Linux** `struct stat`, with field offsets read directly at lines 51–66 and 84–96 (`st_dev @ 0`, `st_ino @ 8`, `st_nlink @ 16`, `st_mode @ 24`, `st_uid @ 28`, `st_gid @ 32`, `st_rdev @ 40`, `st_size @ 48`, `st_blksize @ 56`, `st_blocks @ 64`, `st_atime @ 72`, `st_mtime @ 88`, `st_ctime @ 104`).
   - On 64-bit Darwin (`_DARWIN_USE_64_BIT_INODE` default on `arm64`), `struct stat` is **also 144 bytes**, **but every offset after `st_dev` differs** (`st_dev: i32 @ 0`, `st_mode: u16 @ 4`, `st_nlink: u16 @ 6`, `st_ino: u64 @ 8`, `st_uid: u32 @ 16`, `st_gid: u32 @ 20`, `st_rdev: i32 @ 24`, `st_atimespec @ 32`, `st_mtimespec @ 48`, `st_ctimespec @ 64`, `st_birthtimespec @ 80`, `st_size: i64 @ 96`, `st_blocks: i64 @ 104`, `st_blksize: i32 @ 112`). Note also that AArch64 Linux `struct stat` is **128 bytes** — all three targets have distinct layouts and must be selected per `BuildTarget`.

5. **`errno` Retrieval:**
   - Linux syscalls return `-errno` directly in `rax`/`x0` (`rattle/compiler/backend/runtime/src/linux.rt:58-65`; `rattle/library/std/src/fs/file/calls.rt:117,122`).
   - Darwin `libSystem` functions return `-1` (or `MAP_FAILED` / `NULL`) and store the error code in thread-local storage accessed via `int *___error(void)`. Provide a small `darwin_errno() -> i32` shim so `std::io::Error::from_errno` receives positive Darwin `errno` values (and note numeric differences such as `EAGAIN = 35`, `ENOENT = 2`, `EEXIST = 17`, `EOVERFLOW = 84`).

6. **SIMD (`library/std/src/collections/hash_table/window.rt`):**
   - `rattle/library/std/src/collections/hash_table/window.rt:9-14` is the only SIMD usage in `std` (`i8x16`, `i8x32`, `u8x16`, `simd_to_bitmask`). Lower 128-bit lanes to AArch64 NEON (`cmeq` + bitmask reduction using `shrn`/`mov`/`fmov` pattern) and emulate `i8x32` as two 128-bit NEON registers.

### 4.4 Read-Only Audit: Why `antt` Caching Is Disabled on macOS & `LC_UUID` Fix Design

`antt` disables its on-disk artifact cache on macOS because `linker_build_id()` in `antt/crates/antt-elab/src/artifact.rs` assumes Linux `/proc` and ELF-64:

| File | Lines | Root Cause |
|---|---|---|
| `antt/crates/antt/build.rs` | 17–19 | Passes `-Wl,--build-id=sha1` only when `CARGO_CFG_TARGET_OS == "linux"`. |
| `antt/crates/antt-elab/src/artifact.rs` | 434–449 | `build_stamp()` calls `linker_build_id()`; on `Err(why)`, falls back to `"unidentified-{pid}-{nanos}"`, defeating all cache reuse. |
| `antt/crates/antt-elab/src/artifact.rs` | 455–462 | `linker_build_id()` opens `"/proc/self/exe"` directly; macOS has no `/proc` filesystem. |
| `antt/crates/antt-elab/src/artifact.rs` | 468–518 | `build_id_of()` rejects any file whose first 6 bytes are not `b"\x7fELF\x02\x01"` (line 480) and scans `PT_NOTE` (`4`) segments. |
| `antt/crates/antt-elab/src/artifact.rs` | 522–538 | `build_id_among()` reads only `NT_GNU_BUILD_ID` (`3`) notes named `"GNU\0"`. |
| `antt/crates/antt-elab/src/artifact.rs` | 543–545 | `build_is_identified()` returns `false` whenever `build_stamp().1.is_some()`. |

**Exact Mach-O `LC_UUID` Implementation** (no build-flag changes needed because macOS `ld64` writes `LC_UUID` into every linked executable by default):

1. On `#[cfg(target_os = "macos")]`, read the running executable's header directly from `dyld`'s in-memory mapping via `antt_process_sys::loaded_mach_header()` (backed by `_dyld_get_image_header(0)`), eliminating the rebuild-while-running race where opening `std::env::current_exe()` on disk could observe a different binary replaced at the original path.
2. Validate `magic == 0xfeedfacf` (`MH_MAGIC_64`, little-endian) and bound `sizeofcmds <= 1 << 20`, returning `&'static [u8]` covering the 32-byte `mach_header_64` plus `sizeofcmds` bytes. `antt-process-sys` encapsulates the FFI and slice construction with explicit `// SAFETY:` arguments, preserving `#![forbid(unsafe_code)]` in `antt-elab`.
3. In `antt-elab/src/artifact.rs`, `macho_uuid_from_bytes(&[u8]) -> Option<String>` walks load commands starting at offset `32`:
   - Each command begins with `cmd: u32` and `cmdsize: u32` (`cmdsize >= 8`).
   - When `cmd == 0x1b` (`LC_UUID`) and `cmdsize == 24`, bytes `8..24` contain the 16-byte linker UUID.
   - Format those 16 bytes as lowercase hex (32 chars) and return `Some(hex)`.
4. Reuse the exact existing `build_stamp()` format (`"src-{sources}.bid-{id}"`) so cache invalidation and unit tests behave identically on Linux and macOS.
5. Unit tests in `antt/crates/antt-elab/src/artifact.rs` validate synthetic `mach_header_64` + `LC_UUID` slices (`a_macho_uuid_is_read_from_lc_uuid_and_from_nothing_else`) and verify `build_is_identified()` returns `true` on macOS directly from the loaded header (`the_loaded_mach_header_identifies_the_build_on_macos`).

---

## 5. Verified macOS Roadmap (Bridging `arm64-model/` to `refinement/`)

Rattle's end-to-end verification theorem `IsCompiledFrom` (`rattle/compiler/backend/refinement/README.md:3-34`) currently proves refinement from MIR down to an x86-64/Linux model. It explicitly trusts the CPU, kernel, and vDSO assumptions (lines 19–32).

On macOS, XNU and `libSystem.B.dylib` are proprietary and much larger than Linux's syscall surface — **we do not need to formalize XNU or `libSystem`** to establish verified compilation for Darwin programs:

1. **Reuse `arm64-model/` instruction semantics as the trusted ISA layer:**
   - `arm64-model/Arm64/Isa.lean` defines the 32-bit AArch64 `Instr` AST, `encode`, `decode`, and `decode_encode`.
   - `arm64-model/Arm64/Semantics.lean` defines user-mode state, `NZCV`, byte-addressed memory, and `step` / `run`.
   - Extend `Arm64/Semantics.lean` with a Darwin ABI invariant: `x18` is never read/written by compiled code, `sp % 16 == 0` at every call site, and `x28` is preserved across `bl` boundaries.
2. **Treat `libSystem.B.dylib` calls as axiomatized foreign transition rules (mirroring `refinement/README.md:16,30`):**
   - Just as x86-64 Linux trusts that `clock_gettime` in vDSO matches the syscall spec and uses at most 4,088 bytes of stack (`refinement/README.md:30`), a Darwin refinement spec models each `Starter::Libc` / `libSystem` entry point (`_mmap`, `_munmap`, `_write`, `_pthread_create`, `_clock_gettime`, `___error`, etc.) as an external event obeying Apple AAPCS64 register preservation (`x19`–`x28`, `x29`, `x30`, `sp`).
3. **Verify the Mach-O `MH_OBJECT` emitter independently of `/usr/bin/ld`:**
   - Prove that emitted `MH_OBJECT` bytes satisfy structural header/section/symbol/relocation invariants (`magic`, `cputype`, section bounds, instruction preservation across `LC_SEGMENT_64`, no relocations referencing `x18`).
   - Trust `/usr/bin/ld` and dyld only to resolve the documented `ARM64_RELOC_{BRANCH26,PAGE21,PAGEOFF12}` relocations and attach an ad-hoc `LC_CODE_SIGNATURE` — keeping the TCB compact and auditable.
4. **Keep `Starter::Libc` honest:**
   - Document that macOS `IsCompiledFromDarwin` covers user-mode AArch64 instruction execution and event-trace equivalence against the axiomatized `libSystem` interface, while leaving XNU internals and `dyld` outside the formal proof boundary.

---

## 6. Concrete 6-PR Implementation Roadmap & Status

| PR | Scope | Fork Status (`wcygan/rattle`) |
|---|---|---|
| PR-1 | `BuildTarget::Aarch64Darwin` & `Aarch64Linux` in `resolve` / `driver` | **Merged** (`#16`, `#36`) |
| PR-2 | Mach-O `LC_UUID` build-ID cache support in `antt` (in-memory `dyld` header) | **Merged** (`#26`) |
| PR-3 | `Arm64Reloc` & parameterized `PAGE_SIZE` | **Merged** (`#17`) |
| PR-4 | Pure-Rattle Mach-O `MH_OBJECT` writer, `arm64_baseline` codegen, and `/usr/bin/ld` link | **Merged** (`#18`–`#21`, `#28`–`#30`, `#34`–`#35`, `#37`–`#38`, `#40`–`#41`) |
| PR-5 | Darwin `libSystem` runtime emitter (all 15 ops + 302/302 syscalls) & `arm64_baseline` unification | **Merged** (`#22`, `#25`, `#27`, `#33`) |
| PR-6 | Darwin `library/std/` OS/stat/kqueue/errno/NEON helpers & `#![targets(...)]` rollout (60 crates) | **Merged** (`#23`–`#25`, `#31`–`#32`) |

Each PR below is scoped cleanly so it can be tracked and reviewed independently.

### PR-1: Add `BuildTarget::Aarch64Darwin` to `resolve` and `driver` — *Merged (`#16`)*
- **Files:** `rattle/compiler/resolve/src/collect/options.rt`, `rattle/compiler/resolve/specs/Formats/CollectOptionsBuildTarget.antt`, `rattle/compiler/resolve/proofs/Answers/Collect/Options.antt`, `rattle/compiler/resolve/tests/src/errors.rt`, `rattle/compiler/driver/src/outputs.rt`.
- **Goal:** Recognize `"aarch64-apple-darwin"` in `#![targets(...)]`, serialize it in crate interfaces with passing AnTT proofs, and thread an active target through `driver::Session` (defaulting to `X64Linux`).
- **Acceptance:** Existing x86-64 Linux tests pass unchanged; unit test verifies `BuildTarget::Aarch64Darwin` parsing, sorting, encoding/decoding, and `UnsupportedTarget` diagnostics.

### PR-2: Mach-O `LC_UUID` Build-ID Support in `antt` — *Wave 2 in flight*
- **Files:** `antt/crates/antt-process-sys/src/lib.rs`, `antt/crates/antt-elab/Cargo.toml`, `antt/crates/antt-elab/src/artifact.rs`.
- **Goal:** Enable `antt`'s incremental artifact cache on macOS Apple Silicon by reading `LC_UUID` (`0x1b`) directly from `dyld`'s in-memory `mach_header_64` via `_dyld_get_image_header(0)` (replacing `std::env::current_exe()` on disk).
- **Acceptance:** `antt check` on macOS reports `build_is_identified() == true` and reuses cached artifacts on warm runs; unit tests validate valid/malformed Mach-O slices and the live `dyld` header while preserving `#![forbid(unsafe_code)]` in `antt-elab`.

### PR-3: Generalize `object` Relocations & Parameterize `PAGE_SIZE` — *Merged (`#17`)*
- **Files:** `rattle/compiler/backend/object/src/relocation.rt`, `rattle/compiler/backend/link/src/section.rt`, `rattle/compiler/backend/runtime/src/pages.rt`, `rattle/compiler/backend/runtime/src/launch.rt`.
- **Goal:** Add target-neutral or AArch64 relocation variants (`Branch26`, `Page21`, `PageOff12`) alongside existing x86-64 `Field` variants, and parameterize page size/shift (`4096`/`12` for Linux x86-64, `16384`/`14` for Apple Silicon Darwin).
- **Acceptance:** Zero behavior change on `x86_64-linux`; unit tests cover 16 KiB rounding and `ARM64_RELOC_*` encoding/decoding.

### PR-4: Pure-Rattle Mach-O `MH_OBJECT` Emitter & `/usr/bin/ld` Driver Integration — *Merged (`#18`–`#21`)*
- **Files:** New `rattle/compiler/backend/object/src/macho.rt` (or `backend/link/src/macho.rt`), `rattle/compiler/backend/codegen/src/program.rt` (wiring `Starter::Libc` for Darwin).
- **Goal:** Emit valid 64-bit relocatable Mach-O `.o` files (`__TEXT,__text`, `__TEXT,__cstring`, `__DATA`, `LC_BUILD_VERSION`, `LC_SYMTAB`, leading `_` symbols) and link them via `/usr/bin/ld -arch arm64 -lSystem -syslibroot "$(xcrun --show-sdk-path)" -platform_version macos 15.0 15.0`.
- **Acceptance:** End-to-end smoke test compiles a Rattle program to `.o`, links natively on macOS, passes the §3.2.1 Apple Silicon verification gate, and runs directly on Apple Silicon.

### PR-5: Darwin `libSystem` Runtime Backend (`runtime/darwin`) — *Merged (`#22`, `#25`)*
- **Files:** New `rattle/compiler/backend/runtime/src/darwin/` module replacing `linux.rt` and `vdso.rt` when targeting `Aarch64Darwin`.
- **Goal:** Implement all 15 runtime operations from `linux.rt` on top of stable `libSystem.B.dylib` APIs (16 KiB `mmap`/`munmap`, `pthread_create`/`pthread_exit`, `os_unfair_lock`/`pthread_cond` wait/wake, `clock_gettime`/`mach_absolute_time`, `getrlimit`, `sysctlbyname`, `sigaction`, `_write` panic report, `__exit`, `x28` TLS delta, `x18` strictly untouched, 16-byte `sp` alignment).
- **Acceptance:** Multi-threaded spawn/join, allocation/unmap, timeout wait/wake, and panic reporting tests pass natively on Apple Silicon.

### PR-6: Port `library/std/` OS Layer & Enable `#![targets("x86_64-linux", "aarch64-apple-darwin")]` — *Layouts/helpers merged (`#23`–`#25`); Wave 2 in flight*
- **Files:** `rattle/library/std/src/os/` (new `darwin.rt`), `rattle/library/std/src/fs/status.rt`, `rattle/library/std/src/fs/file/calls.rt`, `rattle/library/std/src/collections/hash_table/window.rt`, plus bottom-up `#![targets(...)]` updates across target-independent `rattle/compiler/` crates.
- **Goal:** Add Darwin 144-byte `struct stat` decoding, `___error()`-based `errno`, `kqueue`/`kevent` event loop, NEON lowering for `window.rt`, and non-variadic wrappers for `openat`/`fcntl`/`ioctl`.
- **Acceptance:** `std` file I/O, directory traversal, sockets, clocks, `HashMap`, and threads run natively on macOS Apple Silicon without Docker or VMs.
