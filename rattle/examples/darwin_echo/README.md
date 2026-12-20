# `darwin_echo` — Native Apple Silicon `kqueue` + TCP Echo / HTTP/1.1 Demo

A compact, contract-annotated Rattle networking demo for Apple Silicon (`aarch64-apple-darwin`) that combines:

- **`std::os::darwin`** wire types and constants: `AF_INET`, `SOCKADDR_IN_BYTES`, `KEVENT_BYTES`, `EVFILT_READ`, `EVFILT_WRITE`, `EV_ADD`, `EV_CLEAR`, `EV_ONESHOT`, `EV_EOF`, `EV_ERROR`, `SockAddrIn`, `Interest`, `Kevent`, `Readiness`, `encode_sockaddr_in` / `decode_sockaddr_in`, `encode_kevent` / `decode_kevent`, `interest_to_kevents`, and `decode_readiness`.
- **`std::net`** loopback sockets (`TcpListener`, `TcpStream`, `SocketAddrV4`, `Ipv4Addr::LOCALHOST`) backed by `libSystem.B.dylib` shims in `rattle/compiler/backend/runtime/darwin_syscalls/` (zero raw `svc #0x80`, zero `x18`).
- **Contract-annotated `#[total]` protocol helpers**:
  - `bytes_equal`: `ensures { result ≡ true → length a.now ≡ length b.now }`
  - `is_http_ok`: `ensures { result ≡ true → 15 ≤ length buf.now }`
  - `is_http_get`: `ensures { result ≡ true → 4 ≤ length buf.now }`
  - `classify_request`: `ensures { result ≤ 2 }`
  - `echo_byte_count`: `requires { 0 < limit }`, `ensures { result ≤ limit }`, `ensures { result ≤ length req.now }`
  - `readiness_action`: `ensures { result ≤ 3 }`

## What It Exercises at Runtime

1. **`std::os::darwin` wire self-test (`run_kqueue_selftest`)**:
   - `sockaddr_in` encode/decode round-trip (length, `AF_INET`, ephemeral port, `127.0.0.1`).
   - `interest_to_kevents` for read + write + oneshot + edge-triggered flags (`EV_ADD | EV_ONESHOT | EV_CLEAR`).
   - `decode_readiness` + `readiness_action` covering readable (`ACT_READ`), writable (`ACT_WRITE`), idle (`ACT_IDLE`), EOF (`ACT_CLOSE`), and error (`ACT_CLOSE`, `errno == 54`).
2. **Loopback HTTP/1.1 `GET /health` round-trip**:
   - Connects over `127.0.0.1:<ephemeral>`, classifies the request, responds with `HTTP/1.1 200 OK` (85 bytes), and verifies the exact response bytes and `HTTP/1.1 200 OK` prefix.
3. **Loopback raw TCP echo round-trip**:
   - Connects over `127.0.0.1:<ephemeral>`, sends `b"rattle-darwin-echo"` (18 bytes), echoes it through `handle_connection`, and verifies byte-for-byte equality.
4. **Non-zero exit on any failure**: exits with status `1` if `kqueue_ok`, `http_ok`, or `echo_ok` is `false`, or if any socket operation returns `Err`.

## Build & Run (Apple Silicon, Zero SSH)

When `rattle/build/rattle-darwin` and `rattle/build/darwin-lib/` are present:

```bash
RATTLE_REMOTE_HOST="" ./rattle/scripts/darwin-dev.sh check rattle/examples/darwin_echo/src/main.rt
RATTLE_REMOTE_HOST="" ./rattle/scripts/darwin-dev.sh prove rattle/examples/darwin_echo/src/main.rt
RATTLE_REMOTE_HOST="" ./rattle/scripts/darwin-dev.sh build rattle/examples/darwin_echo/src/main.rt -o /tmp/darwin_echo
RATTLE_REMOTE_HOST="" ./rattle/scripts/darwin-dev.sh run   rattle/examples/darwin_echo/src/main.rt
```

Direct `rattle-darwin` invocation using prebuilt `darwin-lib/` artifacts:

```bash
LIB=rattle/build/darwin-lib
BIN=rattle/build/rattle-darwin
SRC=rattle/examples/darwin_echo/src/main.rt
SDK="$(xcrun --show-sdk-path)"

IFACES=(); for f in "$LIB"/*.rti; do IFACES+=(--interface "$f"); done
CG_IFACES=(); for f in "$LIB"/*.rtc; do CG_IFACES+=(--codegen-interface "$f"); done
ABI_BODIES=(); for f in "$LIB"/*.rtg; do ABI_BODIES+=(--abi-bodies "$f"); done

"$BIN" check "$SRC" "${IFACES[@]}"
"$BIN" prove "$SRC" --emit-plan "${IFACES[@]}"
"$BIN" build "$SRC" -o /tmp/darwin_echo --sdk "$SDK" \
  --syscalls "$LIB/darwin_syscalls_all.o" --emit-plan \
  "${IFACES[@]}" "${CG_IFACES[@]}" "${ABI_BODIES[@]}"
/usr/bin/ld -arch arm64 -lSystem -syslibroot "$SDK" -platform_version macos 14.0 14.0 \
  -o /tmp/darwin_echo /tmp/darwin_echo.o /tmp/darwin_echo.runtime.o \
  "$LIB/darwin_syscalls_all.o" "$LIB/darwin_stdlib.o"
/tmp/darwin_echo
```

Expected output format:

```text
darwin_echo: kqueue_ok=true http_ok=true echo_ok=true port=<ephemeral> http_bytes=85 echo_bytes=18 elapsed_us=<n>
```

## Measured Apple Silicon Verification

Verified natively on Apple Silicon (`aarch64-apple-darwin`) with `rattle-darwin` and prebuilt `darwin-lib/` artifacts (with `#![targets(...)]` temporarily omitted in a scratch copy because the prebuilt `.rti` files currently record only `x86_64-linux`):

| Step | Exit | Stderr | Wall time | Output / Notes |
|---|---:|---:|---:|---|
| `check` | `0` | `0 B` | `1214 ms` | `ok: checked ... (5 MIR batch(es))` |
| `prove` | `0` | `0 B` | `13295 ms` | `ok: prepared proof session ... (1 module(s))` (`.antt` emission not yet implemented in native driver) |
| `build` | `0` | `0 B` | `8558 ms` | Emitted ARM64 Mach-O `.o` + `.runtime.o` |
| `ld` | `0` | `0 B` | `113 ms` | `0` `ld: warning:` |
| `run` | `0` | `0 B` | `322 ms` | `darwin_echo: kqueue_ok=true http_ok=true echo_ok=true port=49358 http_bytes=85 echo_bytes=18 elapsed_us=873` |

Binary verification gate on the linked executable:

- `otool -hv`: `MH_MAGIC_64 ARM64 ALL EXECUTE ... PIE`
- `x18`/`w18` references: `0`
- `svc` instructions: `0`
- `codesign --verify --strict --verbose=2`: `valid on disk`, `satisfies its Designated Requirement`

### Known Prebuilt-Artifact Note

- Checking `src/main.rt` directly against the prebuilt `darwin-lib/*.rti` files currently fails with `Resolve(DependencyLacksTarget(Aarch64Darwin))` because all seven prebuilt `.rti` files (`core`, `access`, `global`, `alloc`, `heap`, `os`, `std`) lack `aarch64-apple-darwin` in their recorded targets, even though the source crates in `rattle/library/*/src/lib.rt` declare `#![targets("x86_64-linux", "aarch64-apple-darwin")]`. Rebuilding `darwin-lib/*.rti` from current sources resolves this without changing `src/main.rt`.
