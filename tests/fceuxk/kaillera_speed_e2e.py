#!/usr/bin/env python3
"""FCEUXK Qt Kaillera games through a real Kaillera server (EmuLinker-K or any 0.83 server),
optionally behind kaillera_delay_proxy.py, with a 20-30 KB savestate; measures the startup and
savestate synchronization.

Usage: kaillera_speed_e2e.py FCEUX_EXE OUTDIR --server HOST:PORT [--players N] [--speed 1-6]
       [--label TEXT] [--rtt MS --proxy-port PORT] [--tag NAME] [--timeout S]
  --server   the Kaillera server (e.g. EmuLinker-K on 127.0.0.1:27888)
  --rtt      start kaillera_delay_proxy.py on --proxy-port (default 27891) adding MS of round trip
  --speed    the n02 connection type of every player (1 LAN ... 6 Bad)
Needs a display (run it under xvfb-run like run_kaillera_qt_e2e.sh) and xdotool.

The test ROM is the e2e ROM (kaillera_qt_e2e.py) with an NES 2.0 header declaring 32 KB of
battery-backed PRG RAM; every player's .sav holds 24 KB of pseudo-random bytes and 8 KB of zeros,
so player 1's battery in the startup and the savestate (WRAM inside) are 24-27 KB compressed.
Every run uses its own ROM (tag byte), so the room name is new on the server.
Checks per player: startup and savestate synchronization finished; RAM+battery CRC identical on
every player for every frame except while player 1's state was in flight; the same marks; the
chat line as a subtitle; "comment author" and "comment kaillera server <label>" in the movie.
Prints "RESULT <tag> startup|state <bytes> <seconds> <bytes/s> <ticks>" lines.
"""
import argparse
import glob
import os
import re
import shutil
import signal
import subprocess
import sys
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import kaillera_qt_e2e as base  # noqa: E402

STATE_AT, CHAT_AT, DISCONNECT_AT = 300, 600, 900
fails = 0


def check(ok, what):
    global fails
    print(("PASS: " if ok else "FAIL: ") + what, flush=True)
    if not ok:
        fails += 1


def big_rom(tag=7):
    rom = bytearray(base.test_rom(tag))
    rom[7] = 0x08          # NES 2.0
    rom[10] = 0x90         # PRG-NVRAM 64 << 9 = 32 KB, no volatile PRG RAM
    return bytes(rom)


def big_sav(i):
    x = (i * 2654435761 + 12345) % 4294967296
    out = bytearray(32768)
    for k in range(24576):
        x = (x * 1664525 + 1013904223) % 4294967296
        out[k] = x >> 24
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("exe")
    ap.add_argument("out")
    ap.add_argument("--server", required=True)
    ap.add_argument("--players", type=int, default=2)
    ap.add_argument("--speed", type=int, default=1)
    ap.add_argument("--label", default=None)
    ap.add_argument("--rtt", type=float, default=0)
    ap.add_argument("--proxy-port", type=int, default=27891)
    ap.add_argument("--tag", default="run")
    ap.add_argument("--timeout", type=int, default=400)
    a = ap.parse_args()
    exe, out = os.path.abspath(a.exe), os.path.abspath(a.out)
    host, port = a.server.rsplit(":", 1)
    port = int(port)
    root = os.path.join(out, a.tag)
    shutil.rmtree(root, ignore_errors=True)
    os.makedirs(root, exist_ok=True)
    proxy = None
    if a.rtt > 0:
        proxy = subprocess.Popen([sys.executable, os.path.join(HERE, "kaillera_delay_proxy.py"), str(a.proxy_port), host, str(port), str(a.rtt)],
                                 stdout=open(os.path.join(root, "proxy.log"), "w"), stderr=subprocess.STDOUT)
        time.sleep(0.5)
        host, port = "127.0.0.1", a.proxy_port
    label = a.label or "FCEUXK Test Server (%s:%d)" % (host, port)
    # A ROM of its own (tag byte) per run: the server may still list rooms of earlier runs.
    rom = big_rom(1 + os.getpid() % 250)
    title = "Kaillera Test [%08X]" % (zlib.crc32(rom) & 0xFFFFFFFF)
    n = a.players
    suffix = "%04d" % (os.getpid() % 10000)   # unique nicks: the server may still list old sessions
    players = []
    for i in range(1, n + 1):
        d = os.path.join(root, "p%d" % i)
        for sub in ("cfg/sav", "roms", "movies"):
            os.makedirs(os.path.join(d, sub), exist_ok=True)
        with open(os.path.join(d, "roms", "Kaillera Test.nes"), "wb") as f:
            f.write(rom)
        sav = big_sav(i)
        with open(os.path.join(d, "cfg", "sav", "Kaillera Test.sav"), "wb") as f:
            f.write(sav)
        cfg = ["SDL.Sound = 0", "SDL.AutoDetectPAL = 0", "SDL.PAL = 0", "SDL.NewPPU = 0",
               "SDL.FkAutoMovieKaillera = 1", "SDL.FkAutoMovieDir = " + os.path.join(d, "movies"),
               "SDL.FkRecordChat = 1", "SDL.FkShowChat = 1"]
        with open(os.path.join(d, "cfg", "fceux.cfg"), "w") as f:
            f.write("\n".join(cfg) + "\n")
        nick = "S%d_%s" % (i, suffix)
        spec = "mode=%s;addr=%s;port=%d;players=%d;speed=%d;game=%s;nick=%s;state=%d;disconnect=%d;quitend=%d" % (
            "server-create" if i == 1 else "server-join", host, port, n, a.speed, title, nick, STATE_AT,
            DISCONNECT_AT + 150 * (n - i), 2)
        if i == n:
            spec += ";chat=%d:hello from p%d" % (CHAT_AT, n)
        env = dict(os.environ)
        env.update({
            "FCEUX_CONFIG_DIR": os.path.join(d, "cfg"),
            "FCEUX_ROM_PATH": os.path.join(d, "roms"),
            "FCEUXK_KAILLERA_AUTO": spec,
            "FCEUXK_KAILLERA_TRACE": os.path.join(d, "trace.txt"),
            "FCEUXK_KAILLERA_TIMING": os.path.join(d, "timing.txt"),
            "FCEUXK_KAILLERA_TEST_INPUT": str(i * 7919 + n),
            "QT_QPA_PLATFORM": env.get("QT_QPA_PLATFORM", "xcb"),
            "SDL_AUDIODRIVER": "dummy",
        })
        args = [exe] + ([os.path.join(d, "roms", "Kaillera Test.nes")] if i == 1 else [])
        p = subprocess.Popen(args, cwd=d, env=env, stdout=open(os.path.join(d, "stdout.log"), "w"), stderr=subprocess.STDOUT)
        players.append({"i": i, "dir": d, "proc": p, "sav": sav, "trace": os.path.join(d, "trace.txt"), "nick": nick})
        time.sleep(1.0 if i == 1 else 0.4)

    tag = "%s: " % a.tag
    started = all(base.wait_trace(c["trace"], r"^P ", a.timeout) for c in players)
    check(started, tag + "startup synchronization finished on every player")
    transferred = started and all(base.wait_trace(c["trace"], r"^P .*^S .*^P ", a.timeout) for c in players)
    check(transferred, tag + "player 1's savestate reached every player")
    exited = True
    for c in players:
        try:
            c["proc"].wait(timeout=a.timeout if transferred else 5)
        except subprocess.TimeoutExpired:
            exited = False
            c["proc"].kill()
            c["proc"].wait()
    check(exited, tag + "every FCEUXK closed by itself after the game")
    if proxy:
        proxy.send_signal(signal.SIGINT)
        try:
            proxy.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proxy.kill()
    for c in players:
        timing = os.path.join(c["dir"], "timing.txt")
        for line in (open(timing).read().split("\n") if os.path.exists(timing) else []):
            f = line.split()
            if len(f) == 4:
                print("RESULT %s p%d %s %s bytes %s s %.0f B/s %s ticks %.0f ticks/s" % (
                    a.tag, c["i"], f[0], f[3], f[2], int(f[3]) / max(0.001, float(f[2])), f[1], int(f[1]) / max(0.001, float(f[2]))), flush=True)
    if not started:
        for c in players:
            print("---- p%d stdout" % c["i"])
            print(open(os.path.join(c["dir"], "stdout.log"), errors="replace").read()[-1500:])
        print("FAILED: %d" % fails)
        return min(fails, 100)

    traces = [base.read_trace(c["trace"]) for c in players]
    marks0 = [m for m in traces[0][1] if m[0] != "E"]
    print("  " + tag + "player 1 marks: " + " ".join("%s%d" % m for m in traces[0][1]))
    same = True
    for k in range(1, n):
        mk = [m for m in traces[k][1] if m[0] != "E"][:len(marks0)]
        if mk != marks0:
            same = False
            print("  player %d marks: %s" % (k + 1, " ".join("%s%d" % m for m in traces[k][1])))
    check(same, tag + "startup and transfer at the same frame on every player")
    transfer = next((m for m in marks0 if m[0] == "S" and m[1] > 0), None)
    resume = next((m for m in marks0 if transfer and m[0] == "P" and m[1] >= transfer[1]), None)
    compared = bad = window = 0
    for f in sorted(set().union(*[t[0].keys() for t in traces])):
        values = [(k, t[0][f]) for k, t in enumerate(traces) if f in t[0]]
        for k, v in values[1:]:
            compared += 1
            if v != values[0][1]:
                if transfer and resume and transfer[1] - 40 <= f <= resume[1]:
                    window += 1
                else:
                    bad += 1
                    if bad <= 5:
                        print("  mismatch at frame %d player %d" % (f, k + 1))
    print("  %s%d frame comparisons, %d differences while player 1's state was in flight" % (tag, compared, window))
    check(compared > 600 * (n - 1), tag + "frames compared across players")
    check(bad == 0, tag + "RAM and battery identical on every player for every frame")
    authors = ", ".join(c["nick"] for c in players)
    for c in players:
        who = tag + "player %d " % c["i"]
        movies = sorted(glob.glob(os.path.join(c["dir"], "movies", "*kaillera*.fm2")))
        texts = [open(m, errors="replace").read() for m in movies]
        check(len(movies) >= 2, who + "recorded %d Kaillera movie segments" % len(movies))
        if texts:
            check(re.search(r"(?m)^comment author %s$" % re.escape(authors), texts[0]) is not None, who + "movie authors '%s'" % authors)
            check(re.search(r"(?m)^comment kaillera server %s$" % re.escape(label), texts[0]) is not None, who + "movie server comment '%s'" % label)
        check(re.search(r"(?m)^subtitle \d+ %s: hello from p%d$" % (re.escape(players[-1]["nick"]), n), "\n".join(texts)) is not None,
              who + "chat line recorded as a subtitle")
        if c["i"] > 1:
            now = open(os.path.join(c["dir"], "cfg", "sav", "Kaillera Test.sav"), "rb").read()
            check(now == c["sav"], who + "own .sav untouched")
    print("ALL PASSED" if fails == 0 else "FAILED: %d" % fails)
    return min(fails, 100)


if __name__ == "__main__":
    sys.exit(main())
