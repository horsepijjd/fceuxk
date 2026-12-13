#!/usr/bin/env python3
"""Minimal Kaillera 0.83 server for the FCEUXK Qt end-to-end test (run_kaillera_qt_e2e.sh).

Usage: kaillera_test_server.py PORT [DELAY]

Loopback only. Supports what the n02 client uses in a game: login (user and game lists), lobby
chat, creating and joining rooms, starting the game, the ready handshake, per-frame game data
for 1-8 players (GAMEDATA, every player with the same connection speed), in-game chat, drops
(the dropped player's input becomes zeros, the others keep playing), leaving and quitting.
Each datagram carries the three newest instructions; duplicates are dropped by serial number.
Builds on the instruction formats of test_kaillera_server.py (F1).
"""
import select
import socket
import struct
import sys
import time

USERLEAV, USERJOIN, USERLOGN, LONGSUCC, SERVPING, USERPONG, PARTCHAT, GAMECHAT, TMOUTRST = range(1, 10)
GAMEMAKE, GAMRLEAV, GAMRJOIN, GAMRSLST, GAMESTAT, GAMRKICK, GAMESHUT, GAMEBEGN = range(10, 18)
GAMEDATA, GAMCDATA, GAMRDROP, GAMRSRDY, LOGNSTAT, MOTDLINE = range(18, 24)


def log(*args):
    print("[server %.3f]" % (time.time() % 1000), *args, flush=True)


def cstr(data, pos):
    end = data.index(b"\0", pos)
    return data[pos:end], end + 1


class Client:
    def __init__(self, addr, uid):
        self.addr = addr
        self.uid = uid
        self.nick = b""
        self.app = b""
        self.conset = 1
        self.next_in = 0
        self.pending = {}
        self.out_serial = 0
        self.out = []
        self.room = None
        self.player = 0
        self.queue = []
        self.ready = False
        self.dropped = False
        self.logged_in = False


class Room:
    def __init__(self, rid, name, app, owner):
        self.id = rid
        self.name = name
        self.app = app
        self.owner = owner
        self.members = [owner]
        self.playing = False


class Server:
    def __init__(self, port, delay):
        self.delay = delay
        self.hello = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.hello.bind(("127.0.0.1", port))
        self.game = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.game.bind(("127.0.0.1", 0))
        self.clients = {}
        self.rooms = {}
        self.next_uid = 1
        self.next_room = 100
        log("listening on", port, "game port", self.game.getsockname()[1])

    # ---- sending ----
    def send(self, client, op, user=b"", payload=b""):
        body = bytes([op]) + user + b"\0" + payload
        client.out.append((client.out_serial, body))
        client.out_serial = (client.out_serial + 1) & 0xFFFF
        client.out = client.out[-3:]
        datagram = bytes([len(client.out)]) + b"".join(
            struct.pack("<HH", s, len(b)) + b for s, b in reversed(client.out))
        self.game.sendto(datagram, client.addr)

    def logged(self):
        return [c for c in self.clients.values() if c.logged_in]

    def broadcast(self, clients, op, user=b"", payload=b""):
        for c in list(clients):
            self.send(c, op, user, payload)

    def room_status(self, room):
        payload = struct.pack("<IBBB", room.id, 1 if room.playing else 0, len(room.members), 8)
        self.broadcast(self.logged(), GAMESTAT, b"", payload)

    # ---- receiving ----
    def datagram(self, data, addr):
        client = self.clients.get(addr)
        if client is None:
            client = Client(addr, self.next_uid)
            self.next_uid += 1
            self.clients[addr] = client
        if not data:
            return
        count, pos = data[0], 1
        for _ in range(count):
            if pos + 4 > len(data):
                break
            serial, size = struct.unpack_from("<HH", data, pos)
            pos += 4
            body = data[pos:pos + size]
            pos += size
            if ((serial - client.next_in) & 0xFFFF) < 256:
                client.pending[serial] = body
        while client.next_in in client.pending:
            body = client.pending.pop(client.next_in)
            client.next_in = (client.next_in + 1) & 0xFFFF
            try:
                self.instruction(client, body)
            except (ValueError, IndexError, struct.error) as error:
                log("bad instruction from", client.nick, repr(error))

    def instruction(self, c, body):
        op = body[0]
        user, pos = cstr(body, 1)
        payload = body[pos:]
        if op == USERLOGN:
            c.nick = user[:31]
            c.app, p = cstr(payload, 0)
            c.conset = payload[p] if p < len(payload) else 1
            c.logged_in = True
            users = [x for x in self.logged()]
            games = list(self.rooms.values())
            out = struct.pack("<II", len(users), len(games))
            for u in users:
                out += u.nick + b"\0" + struct.pack("<IBHB", 0, 1, u.uid, u.conset)
            for g in games:
                players = ("%d/8" % len(g.members)).encode()
                out += g.name + b"\0" + struct.pack("<I", g.id) + g.app + b"\0" + g.owner.nick + b"\0" + players + b"\0"
                out += bytes([1 if g.playing else 0])
            self.send(c, LONGSUCC, b"", out)
            for other in self.logged():
                if other is not c:
                    self.send(other, USERJOIN, c.nick, struct.pack("<HIB", c.uid, 0, c.conset))
            log("login", c.nick, c.app, "conset", c.conset)
        elif op == PARTCHAT:
            self.broadcast(self.logged(), PARTCHAT, c.nick, payload)
        elif op == GAMEMAKE:
            name, _ = cstr(payload, 0)
            room = Room(self.next_room, name, c.app, c)
            self.next_room += 1
            self.rooms[room.id] = room
            c.room = room
            self.broadcast(self.logged(), GAMEMAKE, c.nick, name + b"\0" + c.app + b"\0" + struct.pack("<I", room.id))
            self.send(c, GAMRJOIN, b"", struct.pack("<I", room.id) + c.nick + b"\0" + struct.pack("<IHB", 0, c.uid, c.conset))
            self.room_status(room)
            log("room", room.id, name, "by", c.nick)
        elif op == GAMRJOIN:
            rid = struct.unpack_from("<I", payload, 0)[0]
            room = self.rooms.get(rid)
            if room is None or room.playing or c.room is not None:
                return
            others = list(room.members)
            out = struct.pack("<I", len(others))
            for o in others:
                out += o.nick + b"\0" + struct.pack("<IHB", 0, o.uid, o.conset)
            room.members.append(c)
            c.room = room
            self.send(c, GAMRSLST, b"", out)
            joined = struct.pack("<I", room.id) + c.nick + b"\0" + struct.pack("<IHB", 0, c.uid, c.conset)
            self.broadcast(room.members, GAMRJOIN, b"", joined)
            self.room_status(room)
            log("join", c.nick, "room", rid, "players", len(room.members))
        elif op == GAMEBEGN:
            room = c.room
            if room is None or room.owner is not c or room.playing:
                return
            room.playing = True
            n = len(room.members)
            for i, m in enumerate(room.members):
                m.player = i + 1
                m.queue = []
                m.ready = False
                m.dropped = False
                self.send(m, GAMEBEGN, b"", struct.pack("<HBB", self.delay, i + 1, n))
            self.room_status(room)
            log("start", room.name, n, "players")
        elif op == GAMRSRDY:
            room = c.room
            if room is None or not room.playing:
                return
            c.ready = True
            if all(m.ready for m in room.members):
                self.broadcast(room.members, GAMRSRDY)
                log("all ready")
        elif op == GAMEDATA:
            room = c.room
            if room is None or not room.playing or c.dropped:
                return
            size = struct.unpack_from("<H", payload, 0)[0]
            c.queue.append(payload[2:2 + size])
            self.relay(room)
        elif op == GAMECHAT:
            if c.room is not None:
                self.broadcast(c.room.members, GAMECHAT, c.nick, payload)
        elif op == GAMRDROP:
            self.drop(c)
        elif op == GAMRLEAV:
            self.leave(c)
        elif op == USERLEAV:
            self.leave(c)
            c.logged_in = False
            msg = payload[2:] if len(payload) > 2 else b"\0"
            self.broadcast(self.logged(), USERLEAV, c.nick, struct.pack("<H", c.uid) + msg)
            del self.clients[c.addr]
            log("quit", c.nick)

    def relay(self, room):
        active = [m for m in room.members if m.player and not m.dropped]
        while active and all(m.queue for m in active):
            chunks = {}
            for m in active:
                chunks[m.player] = m.queue.pop(0)
            conset = max(1, active[0].conset)
            size = len(chunks[active[0].player]) // conset
            out = b""
            for f in range(conset):
                for m in room.members:
                    if not m.player:
                        continue
                    data = chunks.get(m.player)
                    out += data[f * size:(f + 1) * size] if data else bytes(size)
            for m in active:
                self.send(m, GAMEDATA, b"", struct.pack("<H", len(out)) + out)

    def drop(self, c):
        room = c.room
        if room is None or not room.playing or c.dropped or not c.player:
            return
        c.dropped = True
        c.queue = []
        self.broadcast(room.members, GAMRDROP, c.nick, bytes([c.player]))
        log("drop", c.nick, "player", c.player)
        if all(m.dropped for m in room.members if m.player):
            room.playing = False
            for m in room.members:
                m.player = 0
            self.room_status(room)
        else:
            self.relay(room)

    def leave(self, c):
        room = c.room
        if room is None:
            return
        self.drop(c)
        if room.owner is c:
            self.broadcast(self.logged(), GAMESHUT, b"", struct.pack("<I", room.id))
            for m in room.members:
                m.room = None
                m.player = 0
            del self.rooms[room.id]
            log("room closed", room.id)
            return
        self.broadcast(room.members, GAMRLEAV, c.nick, struct.pack("<H", c.uid))
        room.members.remove(c)
        c.room = None
        c.player = 0
        self.room_status(room)

    def run(self):
        while True:
            readable, _, _ = select.select([self.hello, self.game], [], [], 1.0)
            for sock in readable:
                data, addr = sock.recvfrom(65536)
                if sock is self.hello:
                    if data.startswith(b"HELLO0.83"):
                        self.hello.sendto(b"HELLOD00D%d\0" % self.game.getsockname()[1], addr)
                    elif data.startswith(b"PING"):
                        self.hello.sendto(b"PONG\0", addr)
                else:
                    self.datagram(data, addr)


def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 27888
    delay = int(sys.argv[2]) if len(sys.argv) > 2 else 1
    try:
        Server(port, delay).run()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
