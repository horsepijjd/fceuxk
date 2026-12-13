#!/usr/bin/env python3
"""Scripted loopback Kaillera server for test_kaillera_server.cpp.

Usage: test_kaillera_server.py CLIENT_EXECUTABLE
Adapted from the Snes9x++ n02 transport test (same author).
"""
import socket
import struct
import subprocess
import sys
import threading

APP = b"FCEUXK 0.1"


def instruction(op, user=b"", payload=b""):
    return bytes([op]) + user + b"\0" + payload


def packet(*entries):
    return bytes([len(entries)]) + b"".join(
        struct.pack("<HH", sequence, len(body)) + body for sequence, body in entries
    )


def run_server(hello, game):
    request, source = hello.recvfrom(1024)
    assert request == b"HELLO0.83\0", request
    hello.sendto(b"HELLOD00D" + str(game.getsockname()[1]).encode() + b"\0", source)

    def receive(op):
        for _ in range(60):
            data, peer = game.recvfrom(4096)
            if data[5] == op:
                return data, peer
        raise AssertionError(f"Missing Kaillera opcode {op}")

    login, peer = receive(3)
    assert b"Player\0" + APP + b"\0\x01" in login, login
    game.sendto(packet((0, instruction(4, payload=bytes(8)))), peer)
    lobby, _ = receive(7)
    assert b"lobby hello\0" in lobby
    game.sendto(packet((1, instruction(7, b"Player", b"lobby hello\0"))), peer)
    create, _ = receive(10)
    assert b"Test Game\0" in create
    room = b"Test Game\0" + APP + b"\0" + struct.pack("<I", 7)
    game.sendto(packet((2, instruction(10, b"Player", room))), peer)
    receive(17)
    game.sendto(packet((3, instruction(17, payload=struct.pack("<HBB", 0, 1, 1)))), peer)
    chat, _ = receive(8)
    assert b"hello\0" in chat
    receive(21)
    # Kaillera lists newest instructions first. Chat and ready may arrive together.
    game.sendto(packet((5, instruction(21)), (4, instruction(8, b"Player", b"hello\0"))), peer)
    frame, _ = receive(18)
    payload = b"\x05\x00\x01\x02\x03\x04\x05"
    assert frame[7:14] == payload, frame
    game.sendto(packet((6, instruction(18, payload=payload))), peer)
    receive(11)
    receive(1)


def main():
    client = sys.argv[1]
    with socket.socket(type=socket.SOCK_DGRAM) as hello, socket.socket(type=socket.SOCK_DGRAM) as game:
        for endpoint in (hello, game):
            endpoint.bind(("127.0.0.1", 0))
            endpoint.settimeout(5)
        errors = []

        def server():
            try:
                run_server(hello, game)
            except Exception as error:  # reported below
                errors.append(error)

        thread = threading.Thread(target=server)
        thread.start()
        try:
            result = subprocess.run([client, str(hello.getsockname()[1])], timeout=20)
        finally:
            thread.join()
        if errors:
            print(f"[mock server] FAIL: {errors[0]!r}")
            return 1
        print("[mock server] PASS: login, lobby chat, room, game start, chat, frame, leave, quit in order")
        return result.returncode


if __name__ == "__main__":
    sys.exit(main())
