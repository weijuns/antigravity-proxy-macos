#!/usr/bin/env python3
"""Minimal SOCKS5 server used by the integration test.

It performs the no-auth handshake, records the requested target, replies with
a successful CONNECT, and returns a canned HTTP response. It never makes an
outbound connection, so the test is fully offline.
"""
import socket
import struct
import sys
import threading


def recv_exact(sock, count):
    data = b""
    while len(data) < count:
        chunk = sock.recv(count - len(data))
        if not chunk:
            raise ConnectionError("short read")
        data += chunk
    return data


def handle(client, log_path):
    try:
        client.settimeout(10)
        version, nmethods = recv_exact(client, 2)
        if version != 5:
            return
        methods = recv_exact(client, nmethods)
        if 0 not in methods:
            return
        client.sendall(b"\x05\x00")

        version, command, _, atyp = recv_exact(client, 4)
        if atyp == 1:
            host = socket.inet_ntoa(recv_exact(client, 4))
        elif atyp == 3:
            length = recv_exact(client, 1)[0]
            host = recv_exact(client, length).decode("utf-8", "replace")
        elif atyp == 4:
            host = socket.inet_ntop(socket.AF_INET6, recv_exact(client, 16))
        else:
            return
        port = struct.unpack("!H", recv_exact(client, 2))[0]

        with open(log_path, "a", encoding="utf-8") as log:
            log.write(f"{host}:{port}\n")

        # BND.ADDR = 127.0.0.1, BND.PORT = 0
        client.sendall(b"\x05\x00\x00\x01" + socket.inet_aton("127.0.0.1") + struct.pack("!H", 0))
        client.recv(8192)
        client.sendall(b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nOK")
    except Exception as exc:  # noqa: BLE001 - diagnostic helper
        print(f"mock socks5: {exc}", file=sys.stderr)
    finally:
        try:
            client.close()
        except OSError:
            pass


def main():
    if len(sys.argv) < 3:
        print("usage: mock_socks5.py <port> <log>", file=sys.stderr)
        return 2
    port = int(sys.argv[1])
    log_path = sys.argv[2]
    server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    server.bind(("127.0.0.1", port))
    server.listen(16)
    print(f"mock socks5 listening on 127.0.0.1:{port}", flush=True)
    while True:
        client, _ = server.accept()
        threading.Thread(target=handle, args=(client, log_path), daemon=True).start()


if __name__ == "__main__":
    raise SystemExit(main())
