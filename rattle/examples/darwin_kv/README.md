# `darwin_kv` — Native Apple Silicon Key-Value Log Demo

A compact, contract-annotated Rattle CLI demo (`#[total] fn replay_log ... ensures { result <= log.now.len() }`) exercising real `std` features natively on Apple Silicon (`aarch64-apple-darwin`):

- `HashMap<String, String>`, `String`, `format!`, `println!`
- `std::fs::write` and `std::fs::read_to_string` log persistence (`/tmp/rattle_darwin_kv_demo.log`)
- `std::time::Instant` monotonic timing

## Build & Run

Populate `rattle/build/darwin-lib/` once with `rattle/scripts/populate-darwin-lib.sh` (optionally passing `--from <dir>` for prebuilt `.rti`/`.rtc`/`.rtg`/`.o` artifacts) so `rattle/scripts/darwin-dev.sh` auto-discovers `darwin_syscalls_all.o` and prebuilt libraries with zero manual env vars.

```bash
./rattle/scripts/populate-darwin-lib.sh
```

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
- Links and executes natively on Apple Silicon: `Mach-O 64-bit executable arm64`, `x18_refs=0`, valid ad-hoc `codesign`.
- Exact verified output after fixing dynamic `Term::Simd` handling in `arm64_baseline`:
  ```
  darwin_kv: applied=6 keys=3 target=aarch64-apple-darwin backend=arm64_baseline status=verified-mac has_temp=false elapsed_us=771
  ```
