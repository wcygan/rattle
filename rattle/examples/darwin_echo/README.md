# `darwin_echo` — Native Apple Silicon `kqueue` + TCP Echo / HTTP/1.1 Demo

A compact, contract-annotated Rattle networking demo for Apple Silicon (`aarch64-apple-darwin`) that combines:

- **`std::os::darwin`** wire types and constants: `AF_INET`, `SOCKADDR_IN_BYTES`, `KEVENT_BYTES`, `EVFILT_READ`, `EVFILT_WRITE`, `EV_ADD`, `EV_CLEAR`, `EV_ONESHOT`, `EV_EOF`, `EV_ERROR`, `SockAddrIn`, `Interest`, `Kevent`, `Readiness`, `encode_sockaddr_in` / `decode_sockaddr_in`, `encode_kevent` / `decode_kevent`, `interest_to_kevents`, and `decode_readiness`.
- **`std::net`** loopback sockets (`TcpListener`, `TcpStream`, `SocketAddrV4`, `Ipv4Addr::LOCALHOST`) backed by `libSystem.B.dylib` shims in `rattle/compiler/backend/runtime/darwin_syscalls/` (zero raw `svc #0x80`, zero `x18`).
- **Contract-annotated `#[total]` protocol helpers**:
  - `is_http_get`: `ensures { result ≡ true → 4 ≤ length buf.now }`
  - `classify_request`: `ensures { result ≤ 2 }`
  - `echo_byte_count`: `requires { 0 < limit }`, `ensures { result ≤ limit }`, `ensures { result ≤ length req.now }`
  - `readiness_action`: `ensures { result ≤ 3 }`

## Note on `std::os::darwin` & `kqueue` syscalls

`library/std/src/os/darwin.rt` exports `kqueue`/`kevent` constants, structs, and pure little-endian encoders/decoders, and the `_rattle_darwin_sys_kqueue` and `_rattle_darwin_sys_kevent` C shims are now implemented and smoke-tested in `rattle/compiler/backend/runtime/darwin_syscalls/` (`-mmacosx-version-min=14.0`, zero `x18`/`svc`, `sizeof(struct kevent) == 32`). The socket transport in this demo uses `std::net` (which routes through `rattle_darwin_sys_{socket,bind,listen,accept4,connect,recvmsg,sendmsg}` on macOS), while `run_kqueue_selftest` exercises the `std::os::darwin` `sockaddr_in` and `kevent` readiness encoding/decoding layer directly.

## Build & Run (Apple Silicon)

```bash
# Type/resolve check (once core..std .rti/.rtg interfaces are available/auto-discovered)
./rattle/build/rattle-darwin check rattle/examples/darwin_echo/src/main.rt

# Full native link using arm64_baseline object output + Darwin runtime/syscalls
clang -c -arch arm64 -O2 -o global_alloc_darwin.o \
  rattle/compiler/backend/runtime/darwin_syscalls/global_alloc_darwin.c
/usr/bin/ld -arch arm64 -lSystem -syslibroot "$(xcrun --show-sdk-path)" \
  -platform_version macos 14.0 14.0 \
  -o darwin_echo darwin_echo.o runtime.o global_alloc_darwin.o darwin_syscalls_all.o
./darwin_echo
```

Expected output format:

```text
darwin_echo: kqueue_ok=true port=<ephemeral> served=85 resp_bytes=85 elapsed_us=<n>
```

## Verification Notes

- Verified locally that `rattle/examples/darwin_echo/src/main.rt` has clean syntax, zero raw `svc #0x80`, zero `x18`/`w18` references, and zero local machine paths or hardcoded non-loopback IPs.
- `rattle-darwin check` currently requires prebuilt `core..std` `.rti`/`.rtg` interfaces (`cli/darwin` auto-discovery is tracked separately); full link/run awaits that plumbing or passing `core..std` `.rtb`s through `arm64_compile`.
