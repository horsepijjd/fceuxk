#!/usr/bin/env python3
"""FCEUXK Qt Kaillera end-to-end test: 2-4 FCEUXK Qt processes play one game with the native n02
client, peer-to-peer over loopback UDP and through kaillera_test_server.py.

Usage: kaillera_qt_e2e.py FCEUX_EXE OUTDIR [scenario ...]
  scenarios: p2p (2 players), server2, server3, server4 (default: all)
Needs a display (DISPLAY; run_kaillera_qt_e2e.sh starts Xvfb), xdotool and ImageMagick's import
for the chat screenshot.

Each player gets its own storage directory (FCEUX_CONFIG_DIR) with the same test ROM, a
different battery save, player 1 with PAL and the new PPU (the others NTSC and the old PPU).
FCEUXK_KAILLERA_AUTO drives the Kaillera dialog (connect, ready / create, join, start) and the
game script: player 1 saves and loads a state at frame 300, the last player types a chat line
into the >_ prompt at frame 600, every player uses Netplay > Disconnect (player 1 first) and
FCEUXK closes itself after the game. Player 2 has no nickname setting (nick= of n02.ini in its
ROM folder is used); player 1 starts with the ROM loaded, the others load it on gameCallback.
Checks, per player: per-frame RAM+battery CRCs (FCEUXK_KAILLERA_TRACE) identical to every other
player's except while player 1's state is in flight; startup and transfer at the same frames;
automatic movie segments with "comment author ..." and "comment kaillera server ..."; player 1's
region and PPU in the guests' movies, the guests' own settings back in their fceux.cfg; the chat
line as a subtitle in every movie; input of every player in the movie; guests' .sav untouched;
the dialog nickname saved in fceux.cfg. Exit code: number of failed checks.
"""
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
fails = 0


def check(ok, what):
    global fails
    print(("PASS: " if ok else "FAIL: ") + what, flush=True)
    if not ok:
        fails += 1


def test_rom(tag=7):
    """Same bytes as New-KailleraTestRom (kaillera_common.ps1): MMC1 with battery RAM. NMI reads
    the four pads (Four Score) and mixes them with the battery byte into RAM and $6000."""
    rom = bytearray(16 + 32768 + 8192)
    rom[0:16] = bytes([0x4E, 0x45, 0x53, 0x1A, 2, 1, 0x12, 0, 0, 0, 0, 0, 0, 0, 0, 0])
    reset = [0x78, 0xD8, 0xA2, 0xFF, 0x9A,
             0x2C, 0x02, 0x20, 0x10, 0xFB,
             0x2C, 0x02, 0x20, 0x10, 0xFB,
             0xAD, 0x00, 0x60, 0x85, 0x08,
             0xA9, 0x80, 0x8D, 0x00, 0x20,
             0x4C, 0x19, 0xC0]
    nmi = [0x48, 0x8A, 0x48, 0xE6, 0x00,
           0xA9, 0x01, 0x8D, 0x16, 0x40, 0xA9, 0x00, 0x8D, 0x16, 0x40,
           0xA2, 0x18,
           0xAD, 0x16, 0x40, 0x4A, 0x26, 0x01, 0x26, 0x02, 0x26, 0x03,
           0xAD, 0x17, 0x40, 0x4A, 0x26, 0x04, 0x26, 0x05, 0x26, 0x06,
           0xCA, 0xD0, 0xE9,
           0xA5, 0x01, 0x45, 0x04, 0x18, 0x65, 0x07, 0x65, 0x08, 0x85, 0x07,
           0xA6, 0x00, 0x9D, 0x00, 0x02, 0x8D, 0x00, 0x60,
           0x68, 0xAA, 0x68, 0x40]
    prg = 16
    rom[prg + 0x4000:prg + 0x4000 + len(reset)] = bytes(reset)
    rom[prg + 0x4020:prg + 0x4020 + len(nmi)] = bytes(nmi)
    rom[prg + 0x7FFA:prg + 0x8000] = bytes([0x20, 0xC0, 0x00, 0xC0, 0x5E, 0xC0])
    rom[prg + 0x100] = tag
    return bytes(rom)


def incompressible_sav(i):
    """Pseudo-random 8 KB battery save (same generator as run_kaillera_e2e.ps1): the slowest to transfer."""
    x = (i * 2654435761) % 4294967296
    out = bytearray(8192)
    for k in range(8192):
        x = (x * 1664525 + 1013904223) % 4294967296
        out[k] = x >> 24
    return bytes(out)


ROM = test_rom()
TITLE = "Kaillera Test [%08X]" % (zlib.crc32(ROM) & 0xFFFFFFFF)
STATE_AT, CHAT_AT, DISCONNECT_AT = 300, 600, 900


def read_trace(path):
    frames, marks = {}, []
    if not os.path.exists(path):
        return frames, marks
    with open(path) as f:
        for line in f:
            p = line.split()
            if len(p) == 3 and p[0] == "F":
                frames[int(p[1])] = p[2]
            elif len(p) == 2:
                marks.append((p[0], int(p[1])))
    return frames, marks


def wait_trace(path, pattern, seconds):
    end = time.time() + seconds
    while time.time() < end:
        if os.path.exists(path) and re.search(pattern, open(path).read(), re.M | re.S):
            return True
        time.sleep(0.25)
    return False


def last_frame(path):
    frames, _ = read_trace(path)
    return max(frames) if frames else -1


def window_of(pid):
    try:
        out = subprocess.run(["xdotool", "search", "--pid", str(pid), "--onlyvisible", "--name", "^FCEUXK 0"],
                             capture_output=True, text=True, timeout=5).stdout.split()
        return out[0] if out else None
    except (OSError, subprocess.TimeoutExpired):
        return None


def movie_ports(text):
    seen = [0, 0, 0, 0]
    for m in re.finditer(r"(?m)^\|\d+\|([^|\n]*)\|([^|\n]*)\|([^|\n]*)\|?([^|\n]*)", text):
        for i in range(4):
            if re.search(r"[A-Z]", m.group(i + 1)):
                seen[i] += 1
    return seen


def run(exe, out, scenario, n, base_port):
    tag = "%s (%d players): " % (scenario, n)
    root = os.path.join(out, scenario)
    shutil.rmtree(root, ignore_errors=True)
    server = None
    server_port = base_port
    if scenario != "p2p":
        server = subprocess.Popen([sys.executable, os.path.join(HERE, "kaillera_test_server.py"), str(server_port), "1"],
                                  stdout=open(os.path.join(out, scenario + "-server.log"), "w"), stderr=subprocess.STDOUT)
        time.sleep(0.5)
        label = "FCEUXK Test Server (127.0.0.1:%d)" % server_port
    players = []
    for i in range(1, n + 1):
        d = os.path.join(root, "p%d" % i)
        for sub in ("cfg/sav", "roms", "movies"):
            os.makedirs(os.path.join(d, sub), exist_ok=True)
        with open(os.path.join(d, "roms", "Kaillera Test.nes"), "wb") as f:
            f.write(ROM)
        sav = incompressible_sav(i)
        with open(os.path.join(d, "cfg", "sav", "Kaillera Test.sav"), "wb") as f:
            f.write(sav)
        host = i == 1
        cfg = [
            "SDL.Sound = 0",
            "SDL.AutoDetectPAL = 0",
            "SDL.PAL = %d" % (1 if host else 0),
            "SDL.NewPPU = %d" % (1 if host else 0),
            "SDL.FkAutoMovieKaillera = 1",
            "SDL.FkAutoMovieDir = " + os.path.join(d, "movies"),
            "SDL.FkRecordChat = 1",
            "SDL.FkShowChat = 1",
        ]
        with open(os.path.join(d, "cfg", "fceux.cfg"), "w") as f:
            f.write("\n".join(cfg) + "\n")
        nick = "Name%d" % i
        if i == 2:
            with open(os.path.join(d, "roms", "n02.ini"), "w") as f:
                f.write("[kaillera]\nnick=%s\n" % nick)
        if scenario == "p2p":
            spec = "mode=%s;addr=127.0.0.1;port=%d" % ("host" if host else "join", base_port)
            label = "p2p UDP port %d" % base_port if host else "p2p 127.0.0.1:%d" % base_port
        else:
            spec = "mode=%s;addr=127.0.0.1;port=%d;players=%d" % ("server-create" if host else "server-join", server_port, n)
        action = "disconnect"
        if scenario == "server4" and i == 2:
            action = "closerom"   # File > Close ROM ends the game
        elif scenario == "server4" and i == 3:
            action = "quit"       # closing FCEUXK during the game
        # Player 1 owns the server room: when its FCEUXK quits, the server closes the room and ends
        # the game for everyone, so it stays until the others have left.
        quitend = 2 if (i > 1 or scenario == "p2p") else 4 + 4 * (n - 1)
        spec += ";game=%s;state=%d;%s=%d;quitend=%d" % (TITLE, STATE_AT, action, DISCONNECT_AT + 150 * (i - 1), quitend)
        if i != 2:
            spec += ";nick=" + nick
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
        args = [exe] + ([os.path.join(d, "roms", "Kaillera Test.nes")] if host else [])
        p = subprocess.Popen(args, cwd=d, env=env, stdout=open(os.path.join(d, "stdout.log"), "w"), stderr=subprocess.STDOUT)
        players.append({"i": i, "dir": d, "proc": p, "sav": sav, "trace": os.path.join(d, "trace.txt"),
                        "label": label, "nick": nick})
        time.sleep(0.3)

    started = all(wait_trace(c["trace"], r"^P ", 90) for c in players)
    check(started, tag + "startup synchronization finished on every player")
    if started:
        transferred = all(wait_trace(c["trace"], r"^P .*^S .*^P ", 90) for c in players)
        check(transferred, tag + "player 1's savestate reached every player")
        if scenario in ("p2p", "server3"):
            # Screenshot of the chat line on the talker's and player 1's screen (windows side by side).
            for c in players:
                w = window_of(c["proc"].pid)
                if w:
                    subprocess.run(["xdotool", "windowmove", w, str(20 + 600 * (c["i"] - 1)), "40"], timeout=5, capture_output=True)
                    subprocess.run(["xdotool", "windowraise", w], timeout=5, capture_output=True)
                dialogs = subprocess.run(["xdotool", "search", "--pid", str(c["proc"].pid), "--onlyvisible", "--name", "^Kaillera$"],
                                         capture_output=True, text=True, timeout=5).stdout.split()
                for k in dialogs:
                    subprocess.run(["xdotool", "windowmove", k, str(20 + 600 * (c["i"] - 1)), "620"], timeout=5, capture_output=True)
            end = time.time() + 60
            while time.time() < end and last_frame(players[0]["trace"]) < CHAT_AT + 40:
                time.sleep(0.2)
            subprocess.run(["import", "-window", "root", os.path.join(out, "%s-chat-screen.png" % scenario)], timeout=20, capture_output=True)
            for c in (players[0], players[-1]):
                w = window_of(c["proc"].pid)
                if w:
                    shot = os.path.join(out, "%s-chat-p%d.png" % (scenario, c["i"]))
                    r = subprocess.run(["import", "-window", w, shot], timeout=20, capture_output=True, text=True)
                    print("  screenshot %s %s" % (shot, "ok" if r.returncode == 0 and os.path.exists(shot) else "failed: " + r.stderr.strip()))
    exited = True
    for c in players:
        try:
            c["proc"].wait(timeout=150)
        except subprocess.TimeoutExpired:
            exited = False
            c["proc"].kill()
            c["proc"].wait()
    check(exited, tag + "every FCEUXK closed by itself after the game")
    if server:
        server.send_signal(signal.SIGINT)
        try:
            server.wait(timeout=5)
        except subprocess.TimeoutExpired:
            server.kill()
    if not started:
        for c in players:
            print("---- p%d stdout" % c["i"])
            print(open(os.path.join(c["dir"], "stdout.log"), errors="replace").read()[-1500:])
        return

    # ---- traces ----
    traces = [read_trace(c["trace"]) for c in players]
    marks0 = [m for m in traces[0][1] if m[0] != "E"]
    print("  " + tag + "player 1 marks: " + " ".join("%s%d" % m for m in traces[0][1]))
    same = True
    for k in range(1, n):
        mk = [m for m in traces[k][1] if m[0] != "E"][:len(marks0)]
        if mk != marks0:
            same = False
            print("  player %d marks: %s" % (k + 1, " ".join("%s%d" % m for m in traces[k][1])))
    check(same, tag + "startup and transfer at the same frame on every player")
    for k, c in enumerate(players):
        endmark = [m for m in traces[k][1] if m[0] == "E"]
        want = DISCONNECT_AT if scenario == "p2p" else DISCONNECT_AT + 150 * k
        check(len(endmark) == 1 and want <= endmark[0][1] <= want + 30,
              tag + "player %d ended the game cleanly at frame %s (Disconnect/Close ROM/exit at %d)"
              % (c["i"], endmark[0][1] if endmark else "?", want))
    if server:
        slog = open(os.path.join(out, scenario + "-server.log"), errors="replace").read()
        drops = [c["i"] for c in players if re.search(r"drop b'Name%d' player %d" % (c["i"], c["i"]), slog)]
        check(len(drops) == n, tag + "the server saw every player drop (%s)" % drops)
    transfer = next((m for m in marks0 if m[0] == "S" and m[1] > 0), None)
    resume = next((m for m in marks0 if transfer and m[0] == "P" and m[1] >= transfer[1]), None)
    compared = bad = window = 0
    allframes = sorted(set().union(*[t[0].keys() for t in traces]))
    for f in allframes:
        values = [(k, t[0][f]) for k, t in enumerate(traces) if f in t[0]]
        for k, v in values[1:]:
            compared += 1
            if v != values[0][1]:
                if transfer and resume and transfer[1] - 12 <= f <= resume[1]:
                    window += 1
                else:
                    bad += 1
                    if bad <= 5:
                        print("  mismatch at frame %d player %d: %s vs %s (player %d)" % (f, k + 1, v, values[0][1], values[0][0] + 1))
    p1last = max(traces[0][0]) if traces[0][0] else -1
    print("  %s%d frame comparisons, %d differences while player 1's state was in flight" % (tag, compared, window))
    check(p1last >= DISCONNECT_AT - 5, tag + "player 1 emulated %d frames" % p1last)
    check(compared > 600 * (n - 1), tag + "frames compared across players")
    check(bad == 0, tag + "RAM and battery identical on every player for every frame")

    # ---- movies, saves, config ----
    authors = ", ".join("Name%d" % i for i in range(1, n + 1))
    for c in players:
        who = tag + "player %d " % c["i"]
        movies = sorted(glob.glob(os.path.join(c["dir"], "movies", "*kaillera*.fm2")))
        check(len(movies) >= 2, who + "recorded %d Kaillera movie segments" % len(movies))
        texts = [open(m, errors="replace").read() for m in movies]
        alltext = "\n".join(texts)
        if texts:
            first = texts[0]
            check(re.search(r"(?m)^comment author %s$" % re.escape(authors), first) is not None, who + "movie authors '%s'" % authors)
            check(re.search(r"(?m)^comment kaillera server %s$" % re.escape(c["label"]), first) is not None,
                  who + "movie server comment '%s'" % c["label"])
            check(re.search(r"(?m)^palFlag 1$", first) is not None and re.search(r"(?m)^NewPPU 1$", first) is not None,
                  who + "player 1's region (PAL) and PPU in the movie")
        check(re.search(r"(?m)^subtitle \d+ Name%d: hello from p%d$" % (n, n), alltext) is not None,
              who + "chat line recorded as a subtitle")
        ports = movie_ports(alltext)
        check(all(ports[k] > 0 for k in range(n)), who + "input of every player in the movie (%s frames with buttons)"
              % "/".join(str(x) for x in ports[:n]))
        # Synchronization timing (FCEUXK_KAILLERA_TIMING): startup (hellos with player 1's battery), state.
        timing = os.path.join(c["dir"], "timing.txt")
        lines = open(timing).read().split("\n") if os.path.exists(timing) else []
        for line in lines:
            f = line.split()
            if len(f) == 4:
                print("  %s%s: %s bytes in %s ticks, %s s (%.3f s per KB)" % (who, f[0], f[3], f[1], f[2], float(f[2]) * 1024 / max(1, int(f[3]))))
        check(sum(1 for l in lines if l.startswith("startup ")) == 1 and sum(1 for l in lines if l.startswith("state ")) == 1,
              who + "timing of the startup and the savestate transfer logged")
        cfg = open(os.path.join(c["dir"], "cfg", "fceux.cfg"), errors="replace").read()
        if c["i"] > 1:
            now = open(os.path.join(c["dir"], "cfg", "sav", "Kaillera Test.sav"), "rb").read()
            check(now == c["sav"], who + "own .sav untouched (player 1's save stayed in memory)")
            check(re.search(r"(?m)^SDL\.PAL = 0$", cfg) is not None and re.search(r"(?m)^SDL\.NewPPU = 0$", cfg) is not None,
                  who + "own region and PPU settings kept in fceux.cfg")
        want = "" if c["i"] == 2 else c["nick"]
        check(re.search(r"(?m)^SDL\.FkKailleraNickname = ?%s[ \t]*$" % re.escape(want), cfg) is not None,
              who + "Kaillera nickname setting '%s' in fceux.cfg" % want)


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    exe, out = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
    scenarios = sys.argv[3:] or ["p2p", "server2", "server3", "server4"]
    os.makedirs(out, exist_ok=True)
    ports = {"p2p": 27986, "server2": 27990, "server3": 27994, "server4": 27998}
    for s in scenarios:
        n = 2 if s == "p2p" else int(s[-1])
        run(exe, out, s, n, ports.get(s, 28002))
    print("ALL PASSED" if fails == 0 else "FAILED: %d" % fails)
    return min(fails, 100)


if __name__ == "__main__":
    sys.exit(main())
