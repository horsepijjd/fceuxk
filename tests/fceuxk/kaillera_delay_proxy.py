#!/usr/bin/env python3
"""UDP relay between Kaillera clients and a Kaillera server that adds latency (tests only).

Usage: kaillera_delay_proxy.py LISTEN_PORT SERVER_HOST SERVER_PORT RTT_MS [LISTEN_HOST]
                               [--log FILE] [--mark-port PORT]

Clients connect to LISTEN_HOST:LISTEN_PORT (default 127.0.0.1) instead of the server. Every
datagram is delayed by RTT_MS/2 in each direction, so the round trip grows by RTT_MS (order is
kept: the delay is constant). The Kaillera 0.83 handshake is followed: the server's
"HELLOD00D<port>" reply names the client's private game port; the relay opens its own port for
that client, rewrites the reply and relays the game traffic between the two. PING/PONG and
everything else on the connect port is relayed too. Prints a line per client and counters on
SIGINT/SIGTERM.

--log FILE: decodes the game traffic (Kaillera 0.83: a datagram holds a message count and the
newest messages, each "serial u16, length u16, type, body") and writes one line per datagram and
per new game message, with the time the relay received it (ms since the relay started):
  <ms> C <client> <client ip:port>                    a client's game port opened
  <ms> <client> U|D G <n> <bytes> <new>              datagram up (client to server) / down
  <ms> <client> U|D <type hex> <serial> [<data hex>] a new message; 12 game data: its data,
                                                     13 cache hit: the index, 11 start: the body
  <ms> M <text>                                      a mark (UDP datagram to --mark-port)
--mark-port PORT: UDP port on LISTEN_HOST; every datagram received there is logged as a mark
(test scripts send what they see in the emulator windows, so marks and traffic share a clock).
"""
import heapq
import select
import signal
import socket
import sys
import time


def main():
    args = [a for a in sys.argv[1:]]
    log_path = None
    mark_port = 0
    if "--log" in args:
        i = args.index("--log")
        log_path = args[i + 1]
        del args[i:i + 2]
    if "--mark-port" in args:
        i = args.index("--mark-port")
        mark_port = int(args[i + 1])
        del args[i:i + 2]
    if len(args) < 4:
        print(__doc__)
        return 2
    listen_port, server_host, server_port = int(args[0]), args[1], int(args[2])
    one_way = float(args[3]) / 2000.0
    listen_host = args[4] if len(args) > 4 else "127.0.0.1"
    server_ip = socket.gethostbyname(server_host)

    front = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    front.bind((listen_host, listen_port))
    socks = {front: ("front", None)}
    if mark_port:
        marks = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        marks.bind((listen_host, mark_port))
        socks[marks] = ("mark", None)
    connect_up = {}   # client addr -> upstream socket for the connect port
    queue = []        # (due, seq, socket, data, address)
    seq = 0
    stats = {"up": 0, "down": 0}
    running = [True]
    t0 = time.monotonic()
    log = open(log_path, "w", buffering=1 << 20) if log_path else None
    last_serial = {}  # (client, dir) -> newest serial logged

    def stop(*_):
        running[0] = False

    signal.signal(signal.SIGINT, stop)
    signal.signal(signal.SIGTERM, stop)

    def later(sock, data, addr):
        nonlocal seq
        seq += 1
        heapq.heappush(queue, (time.monotonic() + one_way, seq, sock, data, addr))

    def new_socket(role, info):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.bind((listen_host if role == "game" else "0.0.0.0", 0))
        socks[s] = (role, info)
        return s

    def decode(client, direction, data):
        now = "%.1f" % ((time.monotonic() - t0) * 1000.0)
        if not data:
            return
        count = data[0]
        pos = 1
        msgs = []
        while len(msgs) < count and pos + 4 <= len(data):
            serial = data[pos] | (data[pos + 1] << 8)
            length = data[pos + 2] | (data[pos + 3] << 8)
            body = data[pos + 4:pos + 4 + length]
            pos += 4 + length
            msgs.append((serial, body))
        key = (client, direction)
        newest = last_serial.get(key, -1)
        if newest < 0 and msgs:
            newest = (min(m[0] for m in msgs) - 1) & 0xFFFF
        fresh = [m for m in msgs if 0 < ((m[0] - newest) & 0xFFFF) < 0x8000]
        fresh.sort(key=lambda m: (m[0] - newest) & 0xFFFF)
        log.write("%s %d %s G %d %d %d\n" % (now, client, direction, count, len(data), len(fresh)))
        for serial, body in fresh:
            if not body:
                continue
            kind = body[0]
            if kind == 0x12 and len(body) >= 4:
                n = body[2] | (body[3] << 8)
                log.write("%s %d %s 12 %d %s\n" % (now, client, direction, serial, body[4:4 + n].hex()))
            elif kind == 0x13 and len(body) >= 3:
                log.write("%s %d %s 13 %d %d\n" % (now, client, direction, serial, body[2]))
            elif kind in (0x11, 0x14, 0x15):
                log.write("%s %d %s %02x %d %s\n" % (now, client, direction, kind, serial, body[1:].hex()))
        if fresh:
            last_serial[key] = fresh[-1][0]

    print("relay %s:%d -> %s:%d, +%.0f ms round trip" % (listen_host, listen_port, server_ip, server_port, one_way * 2000), flush=True)
    while running[0]:
        timeout = 0.05
        if queue:
            timeout = max(0.0, min(timeout, queue[0][0] - time.monotonic()))
        try:
            ready, _, _ = select.select(list(socks), [], [], timeout)
        except InterruptedError:
            continue
        for s in ready:
            try:
                data, addr = s.recvfrom(65535)
            except OSError:
                continue
            role, info = socks[s]
            if role == "front":
                up = connect_up.get(addr)
                if up is None:
                    up = new_socket("connect-up", addr)
                    connect_up[addr] = up
                later(up, data, (server_ip, server_port))
                stats["up"] += 1
            elif role == "mark":
                if log:
                    log.write("%.1f M %s\n" % ((time.monotonic() - t0) * 1000.0, data.decode("utf-8", "replace").strip()))
                    log.flush()
            elif role == "connect-up":
                client = info
                if data.startswith(b"HELLOD00D"):
                    game_port = int(data[9:].split(b"\0")[0] or b"0")
                    game = new_socket("game", {"client": None, "server": (server_ip, game_port)})
                    up = new_socket("game-up", {"front": game})
                    socks[game][1]["up"] = up
                    mine = game.getsockname()[1]
                    print("client %s:%d: server game port %d relayed on %d" % (client[0], client[1], game_port, mine), flush=True)
                    data = b"HELLOD00D" + str(mine).encode() + b"\0"
                later(front, data, client)
                stats["down"] += 1
            elif role == "game":
                if info["client"] is None and log:
                    log.write("%.1f C %d %s:%d\n" % ((time.monotonic() - t0) * 1000.0, s.getsockname()[1], addr[0], addr[1]))
                info["client"] = addr
                if log:
                    decode(s.getsockname()[1], "U", data)
                later(info["up"], data, info["server"])
                stats["up"] += 1
            elif role == "game-up":
                game = info["front"]
                client = socks[game][1]["client"]
                if client:
                    if log:
                        decode(game.getsockname()[1], "D", data)
                    later(game, data, client)
                    stats["down"] += 1
        now = time.monotonic()
        while queue and queue[0][0] <= now:
            _, _, s, data, addr = heapq.heappop(queue)
            try:
                s.sendto(data, addr)
            except OSError:
                pass
    if log:
        log.close()
    print("relayed %d datagrams up, %d down" % (stats["up"], stats["down"]), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
