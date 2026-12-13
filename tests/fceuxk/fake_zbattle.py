#!/usr/bin/env python3
"""Minimal plain-TCP ZBattle II waiting-game directory for the FCEUXK UI tests.

Usage: fake_zbattle.py PORT [LOGFILE]
Implements the plain (non-TLS) part of the VirtuaNES waiting-game protocol that
src/fceuxk/net/directory.cpp speaks: HOST4/HOSTUDP (VERIFY, the VNPROBE/VNPROOF check of the
host's TCP game port, OK, then PING/COUNT) and LISTUDP/LIST3/LIST2. UDP games are listed without
the port check. Runs until killed.
"""
import binascii
import os
import socket
import sys
import threading

games = {}   # id -> dict(address, players, max, title, nick, transport)
lock = threading.Lock()
log_file = None


def log(text):
    if log_file:
        with lock:
            log_file.write(text + "\n")
            log_file.flush()


def read_line(conn, buf):
    while b"\n" not in buf[0]:
        data = conn.recv(4096)
        if not data:
            return None
        buf[0] += data
    line, buf[0] = buf[0].split(b"\n", 1)
    return line.decode("utf-8", "replace").rstrip("\r")


def probe(ip, port, proof):
    try:
        s = socket.create_connection((ip, port), timeout=5)
        s.sendall(b"VNPROBE\n")
        buf = [b""]
        s.settimeout(5)
        line = read_line(s, buf)
        s.close()
        log("probe %s:%d -> %r" % (ip, port, line))
        return line == "VNPROOF\t" + proof
    except OSError as e:
        log("probe failed: %s" % e)
        return False


def handle(conn, addr):
    buf = [b""]
    game_id = None
    try:
        line = read_line(conn, buf)
        if line is None:
            return
        f = line.split("\t")
        log("%s: %s" % (addr[0], line))
        if f[0] in ("HOST4", "HOSTUDP") and len(f) == 5:
            port, maxp = int(f[1]), int(f[2])
            proof = binascii.hexlify(os.urandom(16)).decode()
            udp = f[0] == "HOSTUDP"
            if udp:
                conn.sendall(("VERIFY\t%s\t%s\n" % (proof, binascii.hexlify(os.urandom(16)).decode())).encode())
                ok = True
            else:
                conn.sendall(("VERIFY\t%s\n" % proof).encode())
                ok = probe(addr[0], port, proof)
            conn.sendall(b"OK\n" if ok else b"ERR_PORT\n")
            if not ok:
                return
            game_id = object()
            with lock:
                games[game_id] = dict(address="%s:%d" % (addr[0], port), players=1, max=maxp, title=f[3], nick=f[4],
                                      transport="udp" if udp else "tcp")
            log("listed %s:%d" % (addr[0], port))
            while True:
                line = read_line(conn, buf)
                if line is None:
                    break
                if line.startswith("COUNT\t"):
                    with lock:
                        games[game_id]["players"] = int(line.split("\t")[1])
                conn.sendall(b"OK\n")
        elif f[0] in ("LISTUDP", "LIST3", "LIST2"):
            out = []
            with lock:
                for g in games.values():
                    if f[0] == "LISTUDP":
                        out.append("GAME\t%s\t%d\t%d\t%s\t%s\t%s" % (g["address"], g["players"], g["max"], g["title"], g["nick"], g["transport"]))
                    elif f[0] == "LIST3":
                        out.append("GAME\t%s\t%d\t%d\t%s\t%s" % (g["address"], g["players"], g["max"], g["title"], g["nick"]))
                    else:
                        out.append("GAME\t%s\t%d\t%s\t%s" % (g["address"], g["max"], g["title"], g["nick"]))
            conn.sendall(("\n".join(out + ["END"]) + "\n").encode())
        else:
            conn.sendall(b"ERR\n")
    except (OSError, ValueError) as e:
        log("error: %s" % e)
    finally:
        if game_id is not None:
            with lock:
                games.pop(game_id, None)
            log("unlisted")
        conn.close()


def main():
    global log_file
    port = int(sys.argv[1])
    if len(sys.argv) > 2:
        log_file = open(sys.argv[2], "a")
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", port))
    srv.listen(16)
    log("listening on %d" % port)
    while True:
        conn, addr = srv.accept()
        threading.Thread(target=handle, args=(conn, addr), daemon=True).start()


if __name__ == "__main__":
    main()
