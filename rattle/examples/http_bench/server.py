#!/usr/bin/env python3
"""Minimal single-threaded HTTP/1.1 benchmark server using raw TCP sockets."""

import socket
import sys

RESPONSE = (
    b"HTTP/1.1 200 OK\r\n"
    b"Content-Type: text/plain\r\n"
    b"Content-Length: 13\r\n"
    b"Connection: keep-alive\r\n"
    b"\r\n"
    b"Hello, world!"
)

RESPONSE_CLOSE = (
    b"HTTP/1.1 200 OK\r\n"
    b"Content-Type: text/plain\r\n"
    b"Content-Length: 13\r\n"
    b"Connection: close\r\n"
    b"\r\n"
    b"Hello, world!"
)


def wants_close(req: bytes) -> bool:
    return b"connection: close" in req.lower()


def handle(conn: socket.socket) -> None:
    conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    buf = bytearray()
    with conn:
        while True:
            end = buf.find(b"\r\n\r\n")
            while end == -1:
                chunk = conn.recv(4096)
                if not chunk:
                    return
                buf.extend(chunk)
                end = buf.find(b"\r\n\r\n")
                if len(buf) > 16384:
                    return
            req = bytes(buf[: end + 4])
            del buf[: end + 4]
            if wants_close(req):
                conn.sendall(RESPONSE_CLOSE)
                return
            conn.sendall(RESPONSE)


def main() -> None:
    addr = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1"
    port = int(sys.argv[2]) if len(sys.argv) > 2 else 18080
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as srv:
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind((addr, port))
        srv.listen(128)
        print(f"listening on {addr}:{port}", flush=True)
        while True:
            conn, _ = srv.accept()
            handle(conn)


if __name__ == "__main__":
    main()
