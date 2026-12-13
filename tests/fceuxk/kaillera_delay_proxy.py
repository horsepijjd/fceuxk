#!/usr/bin/env python3
"""UDP relay between Kaillera clients and a Kaillera server that adds latency (tests only).

Usage: kaillera_delay_proxy.py LISTEN_PORT SERVER_HOST SERVER_PORT RTT_MS [LISTEN_HOST]

Clients connect to LISTEN_HOST:LISTEN_PORT (default 127.0.0.1) instead of the server. Every
datagram is delayed by RTT_MS/2 in each direction, so the round trip grows by RTT_MS (order is
kept: the delay is constant). The Kaillera 0.83 handshake is followed: the server's
"HELLOD00D<port>" reply names the client's private game port; the relay opens its own port for
that client, rewrites the reply and relays the game traffic between the two. PING/PONG and
everything else on the connect port is relayed too. Prints a line per client and counters on
SIGINT/SIGTERM.
"""
import heapq
import select
import signal
import socket
import sys
import time


def main():
    if len(sys.argv) < 5:
        print(__doc__)
        return 2
    listen_port, server_host, server_port = int(sys.argv[1]), sys.argv[2], int(sys.argv[3])
    one_way = float(sys.argv[4]) / 2000.0
    listen_host = sys.argv[5] if len(sys.argv) > 5 else "127.0.0.1"
    server_ip = socket.gethostbyname(server_host)

    front = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    front.bind((listen_host, listen_port))
    socks = {front: ("front", None)}
    connect_up = {}   # client addr -> upstream socket for the connect port
    queue = []        # (due, seq, socket, data, address)
    seq = 0
    stats = {"up": 0, "down": 0}
    running = [True]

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
                info["client"] = addr
                later(info["up"], data, info["server"])
                stats["up"] += 1
            elif role == "game-up":
                game = info["front"]
                client = socks[game][1]["client"]
                if client:
                    later(game, data, client)
                    stats["down"] += 1
        now = time.monotonic()
        while queue and queue[0][0] <= now:
            _, _, s, data, addr = heapq.heappop(queue)
            try:
                s.sendto(data, addr)
            except OSError:
                pass
    print("relayed %d datagrams up, %d down" % (stats["up"], stats["down"]), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
