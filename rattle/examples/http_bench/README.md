# HTTP/1.1 Server & Client Benchmark (Rattle vs. Python)

Minimal single-threaded HTTP/1.1 server and client using raw TCP sockets (`TCP_NODELAY`, `\r\n\r\n` header framing, `Content-Length` parsing, fixed `200 OK` `"Hello, world!"` body) for comparing Rattle against Python on both keep-alive and new-connection-per-request workloads.

## Files

- [`server.rt`](server.rt) / [`client.rt`](client.rt): Rattle (`x86_64-linux`, `#![dialect(Rust)]`, `std::net::{TcpListener, TcpStream}`, `std::time::Instant`).
- [`server.py`](server.py) / [`client.py`](client.py): Matching Python raw-socket baseline (`socket`, `time.perf_counter_ns`).

## Current Status & Results

| Target | Workload | Python | Rattle (`--unproved -O3`) | Speedup |
|---|---|---:|---:|---:|
| **`x86_64-linux`** (Fedora 45, kernel 7.2.11, Python 3.15.3, median of 5 runs) | Keep-alive (`10,000` reqs) | `333.32 ms` (`30,001 req/s`, `33.33 µs/req`) | `222.13 ms` (`45,018 req/s`, `22.21 µs/req`) | **`1.50×`** |
| **`x86_64-linux`** (Fedora 45, kernel 7.2.11, Python 3.15.3, median of 5 runs) | New conn (`1,000` reqs) | `136.24 ms` (`7,340 req/s`, `136.24 µs/req`) | `76.92 ms` (`13,000 req/s`, `76.92 µs/req`) | **`1.77×`** |
| **`aarch64-apple-darwin`** (macOS 26.5.2, Python 3.13.18, median of 5 runs) | Keep-alive (`10,000` reqs) | `173.79 ms` (`57,540 req/s`, `17.38 µs/req`) | `146.61 ms` (`68,207 req/s`, `14.66 µs/req`) (`arm64-darwin`) | **`1.19×`** |
| **`aarch64-apple-darwin`** (macOS 26.5.2, Python 3.13.18, median of 5 runs) | New conn (`1,000` reqs) | `59.82 ms` (`16,717 req/s`, `59.82 µs/req`) | `52.32 ms` (`19,112 req/s`, `52.32 µs/req`) (`arm64-darwin`) | **`1.14×`** |

Cross-language interoperability was verified on both `x86_64-linux` and `aarch64-apple-darwin` (Rattle server ↔ Python client and Python server ↔ Rattle client). Binary sizes: `x86_64-linux` `http_server` 240 KiB, `http_client` 273 KiB; `aarch64-apple-darwin` `http_server_darwin` 35 KiB, `http_client_darwin` 35 KiB.

## Running the Python Baseline

```sh
python3 server.py 127.0.0.1 18080 &
SRV=$!
python3 client.py 127.0.0.1 18080 10000 1000
kill "$SRV"
```

## Compiling & Running on `x86_64-linux` (once `build/rattle` is reachable)

```sh
cd rattle
bazel build --output_groups=code //library/{core,os,access,heap,global,alloc,std}

IFACES=""
for c in core os access heap global alloc std; do
  IFACES="$IFACES $c=bazel-bin/library/$c/$c.rti"
done

build/rattle build --unproved -O3 --crate-name http_server --output build/http_server \
  --library-crates core,os,access,heap,global,alloc,std $IFACES \
  http_server=examples/http_bench/server.rt,core,std

build/rattle build --unproved -O3 --crate-name http_client --output build/http_client \
  --library-crates core,os,access,heap,global,alloc,std $IFACES \
  http_client=examples/http_bench/client.rt,core,std

build/http_server 127.0.0.1 18080 &
SRV=$!
build/http_client 127.0.0.1 18080 10000 1000
kill "$SRV"
```

## Building & Running on `aarch64-apple-darwin`

`rattle/tools/arm64-darwin/src/lower.rt` lowers the `darwin_*` socket and monotonic clock stubs to Mach-O `libSystem.B.dylib` relocations (`_socket`, `_setsockopt`, `_bind`, `_listen`, `_accept`, `_connect`, `_close`, `_clock_gettime_nsec_np`, `_read`, `_write`, `_malloc`, `_free`) using Darwin `sockaddr_in` layout (`sin_len = 16`, `sin_family = 2`) and `CLOCK_UPTIME_RAW = 8`.

1. Emit `.rtb` and Mach-O `.o` via `rattle bodies` and `arm64_darwin`:
   ```sh
   rattle bodies --crate-name http_server_darwin --output http_server_darwin.rtb $IFACES rattle/tools/arm64-darwin/examples/http_server_darwin.rt
   arm64_darwin http_server_darwin.rtb --output http_server_darwin.o

   rattle bodies --crate-name http_client_darwin --output http_client_darwin.rtb $IFACES rattle/tools/arm64-darwin/examples/http_client_darwin.rt
   arm64_darwin http_client_darwin.rtb --output http_client_darwin.o
   ```
2. Link natively on Apple Silicon macOS:
   ```sh
   SDK_PATH="$(xcrun --show-sdk-path)"
   /usr/bin/ld -arch arm64 -lSystem -syslibroot "$SDK_PATH" -platform_version macos 14.0 14.0 \
     -o http_server_darwin http_server_darwin.o
   /usr/bin/ld -arch arm64 -lSystem -syslibroot "$SDK_PATH" -platform_version macos 14.0 14.0 \
     -o http_client_darwin http_client_darwin.o
   ```
3. Run:
   ```sh
   ./http_server_darwin &
   SRV=$!
   ./http_client_darwin
   kill "$SRV"
   ```

Measured on `aarch64-apple-darwin` (macOS 26.5.2, Python 3.13.18):
- Interop Rattle server ↔ Python `client.py`: `keep-alive 183.33 ms`, `new-conn 55.24 ms`
- Interop Python `server.py` ↔ Rattle client: `keep-alive 181.91 ms`, `new-conn 52.38 ms`
- Rattle server ↔ Rattle client (5 runs):
  - Keep-alive (`10,000` reqs): `145.55, 146.42, 146.61, 148.37, 149.77 ms` → median **`146.61 ms`** (`68,207 req/s`, `14.66 µs/req`)
  - New conn (`1,000` reqs): `51.20, 52.24, 52.32, 52.53, 53.16 ms` → median **`52.32 ms`** (`19,112 req/s`, `52.32 µs/req`)
