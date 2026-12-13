#!/usr/bin/env python3
"""Summarizes a kaillera_delay_proxy.py --log capture of a two-player Kaillera game (tests only).

Usage: kaillera_capture_report.py LOG [LOG...]

Each LOG holds one game of Snes9x++ (run_snes9xpp_speed.ps1) or FCEUXK
(run_kaillera_realdll.ps1 -MarkHost/-MarkPort); the first mark "begin <tag> <emulator> conn <n>"
names it. Synchronizations, on the relay's clock:
  startup  from the first game data message of any player to the last player's title showing
           that emulation runs (Snes9x++: "Kaillera P<n>"; FCEUXK: the "Kaillera: synchronizing"
           status gone from the title)
  state    from player 1's title showing the savestate transfer to the last player's title
           without it (both emulators show it until emulation resumes)
Bytes: the blob player 1 announced (Snes9x++: the 0x05 size value; FCEUXK: the 0xD4 begin tick).
Prints per synchronization: bytes, seconds, bytes/s, player 1's modifyPlayValues calls/s (values
it sent upstream), upstream datagrams/s and new messages per datagram, downstream cache hits
(0x13) as a share of the game data messages, and the frame delay the server announced.
"""
import sys


def parse(path):
    marks, clients, up, down, dgrams = [], {}, {}, {}, {}
    info = {}
    caches = {}
    for line in open(path, errors="replace"):
        f = line.split()
        if len(f) < 2:
            continue
        t = float(f[0])
        if f[1] == "M":
            marks.append((t, " ".join(f[2:])))
            continue
        if f[1] == "C":
            clients[int(f[2])] = f[3]
            continue
        cid, d, kind = int(f[1]), f[2], f[3]
        if kind == "G":
            dgrams.setdefault((cid, d), []).append((t, int(f[4]), int(f[7]) if len(f) > 7 else int(f[6])))
        elif kind == "11" and d == "D":
            b = bytes.fromhex(f[5])
            info[cid] = {"delay": b[1] | (b[2] << 8), "player": b[3], "players": b[4]}
        elif kind in ("12", "13"):
            cache = caches.setdefault((cid, d), [])
            if kind == "12":
                data = bytes.fromhex(f[5]) if len(f) > 5 else b""
                cache.append(data)
                if len(cache) > 256:
                    cache.pop(0)
                hit = False
            else:
                idx = int(f[5])
                data = cache[idx] if idx < len(cache) else None
                hit = True
            (up if d == "U" else down).setdefault(cid, []).append((t, data, hit))
    return marks, clients, info, up, down, dgrams


def values(msgs, size):
    out = []
    for t, data, hit in msgs:
        if data is None:
            continue
        for k in range(0, len(data), size):
            out.append((t, data[k:k + size]))
    return out


def report(path):
    marks, clients, info, up, down, dgrams = parse(path)
    begin = [m for m in marks if m[1].startswith("begin ")]
    if not begin:
        print("%s: no begin mark" % path)
        return
    words = begin[0][1].split()
    tag, emu = words[1], words[2]
    conn = int(words[4]) if len(words) > 4 else 0
    by_player = {v["player"]: c for c, v in info.items()}
    if 1 in by_player:
        p1 = by_player[1]
        names = {"p%d" % p: c for p, c in by_player.items()}
        delay = info[p1]["delay"]
        first = min(m[0][0] for m in up.values() if m)
    else:
        # the players were connected to the server directly: marks only (savestate times)
        p1, names, delay, first = None, {"p1": None, "p2": None}, -1, None
    syncs = []
    s9x = emu.startswith("snes9x")

    def title_marks(name):
        return [(t, txt.split(" ", 2)[2] if txt.count(" ") >= 2 else "") for t, txt in marks if txt.startswith("title %s " % name)]

    def phase_end(name, word, after):
        # FCEUXK sets the plain title and then appends the status, so a plain title between two
        # status titles is not the end: the end is the first plain title after the last status.
        tm = [(t, x) for t, x in title_marks(name) if t >= after]
        on = [t for t, x in tm if word in x]
        if not on:
            return None
        e = [t for t, x in tm if t > on[-1] and word not in x]
        return e[0] if e else None

    # startup
    ends = []
    for name in names:
        tm = title_marks(name)
        if s9x:
            e = [t for t, x in tm if "Kaillera P" in x and "savestate" not in x]
            e = e[0] if e else None
        else:
            e = phase_end(name, "synchronizing", 0)
        if e:
            ends.append(e)
    if len(ends) == len(names) and first is not None:
        syncs.append(("startup", first, max(ends)))
    # savestate
    tm1 = title_marks("p1")
    st = [t for t, x in tm1 if "savestate" in x]
    if st:
        ends = [phase_end(name, "savestate", st[0]) for name in names]
        if all(ends):
            syncs.append(("state", st[0], max(ends)))

    v1 = values(up.get(p1, []), 5)
    blobs = []   # (time, size) announced by player 1
    for t, v in v1:
        if len(v) < 5:
            continue
        if s9x and v[0] == 5:
            blobs.append((t, v[1] | (v[2] << 8) | (v[3] << 16) | (v[4] << 24)))
        elif not s9x and v[0] == 0xD4:
            blobs.append((t, ((v[2] & 0x3F) << 16) | (v[3] << 8) | v[4]))
    for kind, a, b in syncs:
        size = 0
        for t, s in blobs:
            if a - 1000 <= t <= b:
                size = s
                break
        secs = (b - a) / 1000.0
        calls = sum(1 for t, _ in v1 if a <= t <= b)
        dg = [x for x in dgrams.get((p1, "U"), []) if a <= x[0] <= b]
        newmsgs = sum(x[2] for x in dg)
        dn = [m for m in down.get(p1, []) if a <= m[0] <= b]
        hits = sum(1 for m in dn if m[2])
        print("ROW %-14s %-8s conn %d delay %2d %-7s %7d B %8.3f s %8.0f B/s %7.0f calls/s  up %6.0f dgram/s %4.2f new msg/dgram  down %6.0f msg/s cache %3.0f%%" % (
            tag, "snes9x++" if s9x else "fceuxk", conn, delay, kind, size, secs, size / secs if secs else 0,
            calls / secs if secs else 0, len(dg) / secs if secs else 0, newmsgs / len(dg) if dg else 0,
            len(dn) / secs if secs else 0, 100.0 * hits / len(dn) if dn else 0))
    if not syncs:
        print("%s: no synchronization found (%d marks)" % (tag, len(marks)))


for p in sys.argv[1:]:
    report(p)
