#!/usr/bin/env python3
"""Minimal HTTP/1.1 benchmark client using raw TCP sockets."""

import socket
import sys
import time

REQ_KEEPALIVE = (
    b"GET / HTTP/1.1\r\n"
    b"Host: 127.0.0.1\r\n"
    b"Connection: keep-alive\r\n"
    b"\r\n"
)

REQ_CLOSE = (
    b"GET / HTTP/1.1\r\n"
    b"Host: 127.0.0.1\r\n"
    b"Connection: close\r\n"
    b"\r\n"
)


def read_response(sock: socket.socket, buf: bytearray) -> bytes:
    while True:
        end = buf.find(b"\r\n\r\n")
        if end != -1:
            headers = bytes(buf[:end])
            content_len = 0
            for line in headers.split(b"\r\n")[1:]:
                if line.lower().startswith(b"content-length:"):
                    content_len = int(line.split(b":", 1)[1].strip())
                    break
            total = end + 4 + content_len
            while len(buf) < total:
                chunk = sock.recv(4096)
                if not chunk:
                    raise RuntimeError("unexpected EOF reading HTTP body")
                buf.extend(chunk)
            body = bytes(buf[end + 4 : total])
            del buf[:total]
            return body
        chunk = sock.recv(4096)
        if not chunk:
            raise RuntimeError("unexpected EOF reading HTTP headers")
        buf.extend(chunk)


def bench_keepalive(host: str, port: int, count: int) -> None:
    with socket.create_connection((host, port)) as sock:
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        buf = bytearray()
        # Warmup
        sock.sendall(REQ_KEEPALIVE)
        body = read_response(sock, buf)
        assert body == b"Hello, world!", body

        t0 = time.perf_counter_ns()
        for _ in range(count):
            sock.sendall(REQ_KEEPALIVE)
            body = read_response(sock, buf)
            if body != b"Hello, world!":
                raise RuntimeError(f"bad body: {body!r}")
        elapsed_ns = time.perf_counter_ns() - t0
    elapsed_s = elapsed_ns / 1e9
    rps = count / elapsed_s
    us = (elapsed_ns / count) / 1e3
    print(f"keep-alive: {count} reqs in {elapsed_s*1000:.2f} ms ({rps:,.0f} req/s, {us:.2f} us/req)")


def bench_close(host: str, port: int, count: int) -> None:
    # Warmup
    with socket.create_connection((host, port)) as sock:
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        sock.sendall(REQ_CLOSE)
        assert read_response(sock, bytearray()) == b"Hello, world!"

    t0 = time.perf_counter_ns()
    for _ in range(count):
        with socket.create_connection((host, port)) as sock:
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            sock.sendall(REQ_CLOSE)
            body = read_response(sock, bytearray())
            if body != b"Hello, world!":
                raise RuntimeError(f"bad body: {body!r}")
    elapsed_ns = time.perf_counter_ns() - t0
    elapsed_s = elapsed_ns / 1e9
    rps = count / elapsed_s
    us = (elapsed_ns / count) / 1e3
    print(f"new-conn:   {count} reqs in {elapsed_s*1000:.2f} ms ({rps:,.0f} req/s, {us:.2f} us/req)")


def main() -> None:
    host = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1"
    port = int(sys.argv[2]) if len(sys.argv) > 2 else 18080
    keepalive_n = int(sys.argv[3]) if len(sys.argv) > 3 else 10000
    close_n = int(sys.argv[4]) if len(sys.argv) > 4 else 1000
    bench_keepalive(host, port, keepalive_n)
    bench_close(host, port, close_n)


if __name__ == "__main__":
    main()
