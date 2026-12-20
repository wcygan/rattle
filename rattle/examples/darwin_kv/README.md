# `darwin_kv` — Native Apple Silicon Key-Value Log Demo

A compact, contract-annotated Rattle CLI demo (`#[total] fn replay_log ... ensures { result <= log.now.len() }`) exercising real `std` features natively on Apple Silicon (`aarch64-apple-darwin`):

- `HashMap<String, String>`, `String`, `format!`, `println!`
- `std::fs::write` and `std::fs::read_to_string` log persistence (`/tmp/rattle_darwin_kv_demo.log`)
- `std::time::Instant` monotonic timing

## Build & Run

Cross-compile `darwin_kv.rtb` + `core..std` `.rtb`s with `arm64_compile`, then link and run natively on Apple Silicon with `global_alloc_darwin.o` and `darwin_syscalls_all.o`:

```bash
clang -c -arch arm64 -O2 -o global_alloc_darwin.o \
  rattle/compiler/backend/runtime/darwin_syscalls/global_alloc_darwin.c
/usr/bin/ld -arch arm64 -lSystem -syslibroot "$(xcrun --show-sdk-path)" \
  -platform_version macos 14.0 14.0 \
  -o darwin_kv darwin_kv.o runtime.o global_alloc_darwin.o darwin_syscalls_all.o
./darwin_kv
```

## Status (2026-12-19)

- Compiles to MIR (`rattle bodies`) with zero errors.
- Links and executes natively on Apple Silicon: `Mach-O 64-bit executable arm64`, `x18_refs=0`, valid ad-hoc `codesign`, `elapsed_us=488`.
- **Known `arm64_baseline` bug surfaced by dogfooding:** `str::lines()` (`core::slice::words::first_place`) skipped `\n` inside the 32-byte `qoff=16` half of `is_in_block` (bytes 31 and 58) while matching byte 75 (`qoff=0`), yielding `applied=4 keys=2` instead of `applied=6 keys=3`. Kept as a real-world regression target for the next `arm64_baseline` SIMD pass.
