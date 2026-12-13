#!/usr/bin/env python3
"""FCEUXK native netplay end-to-end test for the Qt build (Linux/macOS port of run_netplay_e2e.ps1).

Usage: netplay_qt_e2e.py FCEUX_EXE OUTDIR [scenario ...]   (default: all scenarios)
Needs a display (run_netplay_qt_e2e.sh starts Xvfb). Exit code: number of failed checks (max 100).

Each instance runs from its own storage directory (FCEUX_CONFIG_DIR: fceux.cfg, saves, received
ROMs; movies in <peer>/movies) and runs the netplay self-test of src/fceuxk/netglue.cpp
(FCEUXK_NETTEST_* variables): the host waits for the players, starts the game, every peer feeds
generated input, logs a RAM hash per confirmed frame and sends a chat line; the host ends the
session after the checked frames and every FCEUXK closes the game and exits.

Checks per scenario: identical RAM hashes, pads and masks on every peer for every checked frame;
chat lines at the same frame everywhere; an automatic movie per peer with "comment author", the
"comment netplay <address>" line, the chat subtitles and identical input records; the host wrote
its .sav, guests' and spectators' .sav files are untouched (guests start with their own .sav);
the scenario's extras (ROM transfer into received/, encryption report, host state load, rollback
WAV containing only presented frames).

Environment for tests between machines (cross-platform check):
  FK_E2E_ROLE=host|guest|spectator   run one peer of the first given scenario only
  FK_E2E_ADDRESS=<ip:port>           guest address (default 127.0.0.1:<scenario port>)
  FK_E2E_LOOPBACK=0                  listen on every interface
The single-peer mode writes the log and exits with the self-test result; compare the logs with
compare_netplay_logs.py.
"""
import glob
import os
import re
import shutil
import signal
import subprocess
import sys
import time

fails = 0
total = 0


def check(ok, what):
    global fails, total
    total += 1
    print(("  PASS: " if ok else "  FAIL: ") + what, flush=True)
    if not ok:
        fails += 1


def test_rom():
    """The ROM of run_netplay_e2e.ps1 (New-TestRom): MMC1 with battery RAM; the main loop reads
    all four controllers every frame and folds the bits into RAM and battery RAM."""
    rom = bytearray(16 + 32768 + 8192)
    rom[0:16] = bytes([0x4E, 0x45, 0x53, 0x1A, 2, 1, 0x12, 0, 0, 0, 0, 0, 0, 0, 0, 0])
    code = [
        0x78, 0xD8, 0xA2, 0xFF, 0x9A,
        0x2C, 0x02, 0x20, 0x10, 0xFB,
        0xA9, 0x01, 0x8D, 0x16, 0x40, 0xA9, 0x00, 0x8D, 0x16, 0x40,
        0xA0, 0x18,
        0xAD, 0x16, 0x40, 0x29, 0x03, 0x85, 0x02, 0xA5, 0x00, 0x0A, 0x18, 0x65, 0x00, 0x18, 0x65, 0x02,
        0x18, 0x65, 0x01, 0x85, 0x00, 0x18, 0x65, 0x01, 0x85, 0x01, 0x88, 0xD0, 0xE3,
        0xA0, 0x18,
        0xAD, 0x17, 0x40, 0x29, 0x03, 0x85, 0x02, 0xA5, 0x00, 0x0A, 0x18, 0x65, 0x00, 0x18, 0x65, 0x02,
        0x18, 0x65, 0x01, 0x85, 0x00, 0x18, 0x65, 0x01, 0x85, 0x01, 0x88, 0xD0, 0xE3,
        0xE6, 0x03, 0xA6, 0x03, 0xA5, 0x00, 0x9D, 0x00, 0x02, 0x8D, 0x00, 0x60,
        0xA5, 0x01, 0x8D, 0x01, 0x60, 0x9D, 0x00, 0x61,
        0x4C, 0x05, 0xC0]
    prg = 16
    rom[prg + 0x4000:prg + 0x4000 + len(code)] = bytes(code)
    for v in (0x7FFA, 0x7FFC, 0x7FFE):
        rom[prg + v] = 0x00
        rom[prg + v + 1] = 0xC0
    return bytes(rom)


ROM = test_rom()

SCENARIOS = [
    dict(name="tcp-delay-spectator", transport="tcp", rollback=0, port=4261,
         peers=[("host", "Alice"), ("guest", "Bob"), ("spectator", "Dave")]),
    dict(name="tcp-rollback-stateload", transport="tcp", rollback=1, delay=0, port=4263, stateload=300,
         peers=[("host", "Alice"), ("guest", "Bob")]),
    dict(name="udp-delay", transport="udp", rollback=0, port=4265,
         peers=[("host", "Alice"), ("guest", "Bob")]),
    dict(name="udp-rollback-3p-spectator", transport="udp", rollback=1, delay=0, port=4267,
         peers=[("host", "Alice"), ("guest", "Bob"), ("guest", "Carol"), ("spectator", "Dave")]),
    dict(name="tcp-rollback-4p", transport="tcp", rollback=1, delay=0, port=4275,
         peers=[("host", "Alice"), ("guest", "Bob"), ("guest", "Carol"), ("guest", "Erin")]),
    dict(name="tcp-romtransfer", transport="tcp", rollback=0, port=4269, romtransfer=1,
         peers=[("host", "Alice"), ("guest", "Bob", "norom")]),
    dict(name="tcp-encryption-data", transport="tcp", rollback=1, port=4271, encryption="data",
         peers=[("host", "Alice"), ("guest", "Bob")]),
    dict(name="udp-encryption-all", transport="udp", rollback=0, port=4273, encryption="all",
         peers=[("host", "Alice"), ("guest", "Bob")]),
    # Single-peer scenarios for tests between machines (FK_E2E_ROLE); not run by default.
    dict(name="cross-tcp", transport="tcp", rollback=1, port=4301, manual=True, peers=[]),
    dict(name="cross-udp", transport="udp", rollback=1, port=4303, manual=True, peers=[]),
    dict(name="cross-tcp-data", transport="tcp", rollback=1, port=4305, encryption="data", manual=True, peers=[]),
    dict(name="cross-udp-all", transport="udp", rollback=0, port=4307, encryption="all", manual=True, peers=[]),
]


def read_log(path):
    r = dict(frames={}, chat=[], lines=[], done=False, rollbacks=0, exit=None, stateloads=[], connections=[], audio=None)
    if not os.path.exists(path):
        return r
    r["lines"] = open(path, errors="replace").read().splitlines()
    for l in r["lines"]:
        m = re.match(r"^F (\d+) (\S+) (\S+) (\S+)$", l)
        if m:
            r["frames"][int(m.group(1))] = "%s %s %s" % (m.group(2), m.group(3), m.group(4))
            continue
        m = re.match(r"^CHAT (\d+) (.*)$", l)
        if m:
            r["chat"].append("%s %s" % (m.group(1), m.group(2)))
        elif l.startswith("DONE"):
            r["done"] = True
            m = re.search(r"rollbacks=(\d+)", l)
            if m:
                r["rollbacks"] = int(m.group(1))
        elif re.match(r"^EXIT -?\d+", l):
            r["exit"] = int(l.split()[1])
        elif l.startswith("STATELOAD "):
            r["stateloads"].append(int(l.split()[1]))
        elif l.startswith("GAMECONNECTION "):
            r["connections"].append(l[len("GAMECONNECTION "):])
        else:
            m = re.match(r"^AUDIO samples=(\d+) visible=(\d+) silent=(\d+) silentOutput=(\d+)", l)
            if m:
                r["audio"] = dict(samples=int(m.group(1)), visible=int(m.group(2)), silent=int(m.group(3)),
                                  silentOutput=int(m.group(4)))
    return r


def peer_env(s, role, nick, pd, players, spectators, frames, timeout):
    env = dict(os.environ)
    port = s["port"]
    env.update({
        "FCEUX_CONFIG_DIR": os.path.join(pd, "cfg"),
        "FCEUX_ROM_PATH": os.path.join(pd, "roms"),
        "FCEUXK_NETTEST": os.path.join(pd, "netplay.log"),
        "FCEUXK_NETTEST_ROLE": role,
        "FCEUXK_NETTEST_NICK": nick,
        "FCEUXK_NETTEST_TRANSPORT": s["transport"],
        "FCEUXK_NETTEST_ROLLBACK": str(s["rollback"]),
        "FCEUXK_NETTEST_PORT": str(port),
        "FCEUXK_NETTEST_ADDRESS": os.environ.get("FK_E2E_ADDRESS", "127.0.0.1:%d" % port),
        "FCEUXK_NETTEST_LOOPBACK": os.environ.get("FK_E2E_LOOPBACK", "1"),
        "FCEUXK_NETTEST_PLAYERS": str(players),
        "FCEUXK_NETTEST_SPECTATORS": str(spectators),
        "FCEUXK_NETTEST_FRAMES": str(frames),
        "FCEUXK_NETTEST_TIMEOUT": str(timeout),
        "FCEUXK_NETTEST_ROM_TRANSFER": str(s.get("romtransfer", 0)),
        "FCEUXK_NETTEST_ENCRYPTION": s.get("encryption", "none"),
        "FCEUXK_NETTEST_DELAY": str(s.get("delay", -1)),
        "FCEUXK_NETTEST_WAV": "1" if s["rollback"] else "0",
        "FCEUXK_NETTEST_STATE_LOAD": str(s.get("stateload", 0)),
        "QT_QPA_PLATFORM": env.get("QT_QPA_PLATFORM", "xcb"),
        "SDL_AUDIODRIVER": env.get("SDL_AUDIODRIVER", "dummy"),
    })
    return env


def prepare_peer(pd, role, norom, index):
    for sub in ("cfg/sav", "roms", "movies"):
        os.makedirs(os.path.join(pd, sub), exist_ok=True)
    cfg = [
        "SDL.Sound = 1",
        "SDL.AutoDetectPAL = 0",
        "SDL.PAL = 0",
        "SDL.FkAutoMovieNative = 1",
        "SDL.FkAutoMovieDir = " + os.path.join(pd, "movies"),
        "SDL.FkRecordChat = 1",
        "SDL.FkShowChat = 1",
    ]
    with open(os.path.join(pd, "cfg", "fceux.cfg"), "w") as f:
        f.write("\n".join(cfg) + "\n")
    rom = os.path.join(pd, "netplay-test.nes")
    sav = None
    if not norom:
        with open(rom, "wb") as f:
            f.write(ROM)
        if role != "host":
            # The guest's own battery save: it must stay untouched (the host's save is loaded instead).
            sav = bytes(((index * 29 + k * 7) & 0xFF) for k in range(8192))
            with open(os.path.join(pd, "cfg", "sav", "netplay-test.sav"), "wb") as f:
                f.write(sav)
    return (None if norom else rom), sav


def run_single(exe, out, s, role, frames, timeout):
    """One peer only (tests between machines). Returns the self-test exit code."""
    pd = os.path.join(out, "%s-%s" % (s["name"], role))
    shutil.rmtree(pd, ignore_errors=True)
    nick = os.environ.get("FK_E2E_NICK", "Linux" + role.capitalize())
    rom, _ = prepare_peer(pd, role, False, 1)
    players = int(os.environ.get("FK_E2E_PLAYERS", "2"))
    env = peer_env(s, role, nick, pd, players, int(os.environ.get("FK_E2E_SPECTATORS", "0")), frames, timeout)
    p = subprocess.Popen([exe, rom], cwd=pd, env=env, stdout=open(os.path.join(pd, "stdout.log"), "w"),
                         stderr=subprocess.STDOUT)
    try:
        p.wait(timeout=timeout + 30)
    except subprocess.TimeoutExpired:
        p.kill()
        p.wait()
    log = read_log(os.path.join(pd, "netplay.log"))
    print("  log: %s (%d frames, done=%s, exit=%s)" % (os.path.join(pd, "netplay.log"), len(log["frames"]),
                                                     log["done"], log["exit"]))
    for l in log["lines"]:
        if not l.startswith("F "):
            print("   | " + l)
    return 0 if log["done"] and log["exit"] == 0 else 1


def dump_and_kill(p, exe, stdout_path):
    """A hung instance: SIGUSR1 makes FCEUXK write every thread's backtrace to stderr (test
    diagnostics in FkNetplay.cpp); the frames are resolved with addr2line into stacks.txt."""
    try:
        p.send_signal(signal.SIGUSR1)
        time.sleep(1.5)
    except OSError:
        pass
    p.kill()
    p.wait()
    try:
        text = open(stdout_path, errors="replace").read()
    except OSError:
        return
    if "---- thread" not in text:
        return
    out = []
    for line in text.splitlines():
        m = re.search(r"\(\+(0x[0-9a-f]+)\)", line)
        if m and os.path.basename(exe) in line:
            try:
                r = subprocess.run(["addr2line", "-f", "-C", "-e", exe, hex(int(m.group(1), 16) - 1)],
                                   capture_output=True, text=True, timeout=10)
                out.append("  " + r.stdout.split("\n")[0])
                continue
            except (OSError, subprocess.TimeoutExpired):
                pass
        if line.startswith("---- thread") or "(" in line:
            out.append(line if line.startswith("----") else "  " + line)
    with open(os.path.join(os.path.dirname(stdout_path), "stacks.txt"), "w") as f:
        f.write("\n".join(out) + "\n")


def run(exe, out, s, frames, timeout):
    print("== " + s["name"], flush=True)
    root = os.path.join(out, s["name"])
    shutil.rmtree(root, ignore_errors=True)
    os.makedirs(root)
    peers = [dict(role=p[0], nick=p[1], norom=len(p) > 2 and p[2] == "norom") for p in s["peers"]]
    players = len([p for p in peers if p["role"] != "spectator"])
    spectators = len(peers) - players
    procs = []
    for i, peer in enumerate(peers):
        pd = os.path.join(root, "%d-%s" % (i, peer["nick"]))
        rom, sav = prepare_peer(pd, peer["role"], peer["norom"], i)
        peer["dir"], peer["sav"] = pd, sav
        env = peer_env(s, peer["role"], peer["nick"], pd, players, spectators, frames, timeout)
        args = [exe] + ([rom] if rom else [])
        procs.append(subprocess.Popen(args, cwd=pd, env=env, stdout=open(os.path.join(pd, "stdout.log"), "w"),
                                      stderr=subprocess.STDOUT))
        time.sleep(0.3)
    deadline = time.time() + timeout + 30
    for i, p in enumerate(procs):
        try:
            p.wait(timeout=max(1, deadline - time.time()))
        except subprocess.TimeoutExpired:
            dump_and_kill(p, exe, os.path.join(peers[i]["dir"], "stdout.log"))
            print("  (killed %s, thread backtraces in %s)" % (peers[i]["nick"], os.path.join(peers[i]["dir"], "stacks.txt")))
    time.sleep(0.3)

    logs = [read_log(os.path.join(p["dir"], "netplay.log")) for p in peers]
    for k, lg in enumerate(logs):
        check(lg["done"] and lg["exit"] == 0, "%s finished %d frames and exited cleanly (exit %s)" % (peers[k]["nick"], frames, lg["exit"]))
        if not lg["done"]:
            for l in lg["lines"][-6:]:
                print("     | " + l)
            tail = open(os.path.join(peers[k]["dir"], "stdout.log"), errors="replace").read().splitlines()[-6:]
            for l in tail:
                print("     > " + l)
    ref = logs[0]
    for k in range(1, len(logs)):
        missing = diff = 0
        first = -1
        for f in range(frames):
            if f not in logs[k]["frames"] or f not in ref["frames"]:
                missing += 1
                continue
            if logs[k]["frames"][f] != ref["frames"][f]:
                diff += 1
                if first < 0:
                    first = f
        detail = " first at frame %d: %s vs %s" % (first, ref["frames"][first], logs[k]["frames"][first]) if first >= 0 else ""
        check(missing == 0 and diff == 0, "%s in sync with the host for %d frames (missing %d, different %d%s)"
              % (peers[k]["nick"], frames, missing, diff, detail))
    distinct = len(set(v.split()[0] for v in ref["frames"].values()))
    check(distinct > frames / 2, "RAM hashes change from frame to frame (%d distinct)" % distinct)
    pads = len(set(v.split()[1] for v in ref["frames"].values()))
    check(pads > 10, "controller input varies (%d distinct pad sets)" % pads)

    hello = lambda lg: [c for c in lg["chat"] if re.search(r"hello from P\d", c)]
    for k, lg in enumerate(logs):
        c = hello(lg)
        check(len(c) == players and c == hello(ref), "%s got every chat line at the same frame (%s)" % (peers[k]["nick"], "; ".join(c)))

    names = ", ".join(p["nick"] for p in peers if p["role"] != "spectator")
    records = []
    for k, peer in enumerate(peers):
        n = peer["nick"]
        movies = sorted(glob.glob(os.path.join(peer["dir"], "movies", "* netplay*.fm2")), key=os.path.getmtime)
        want = 2 if s.get("stateload") else 1
        check(len(movies) == want, "%s has %d automatic netplay movie(s) (found %d)" % (n, want, len(movies)))
        if not movies:
            records.append([])
            continue
        text = open(movies[0], errors="replace").read()
        label = r"\(host\) port %d" % s["port"] if peer["role"] == "host" else re.escape("127.0.0.1:%d" % s["port"])
        check(re.search(r"(?m)^comment author %s\r?$" % re.escape(names), text) is not None, "%s movie: comment author %s" % (n, names))
        check(re.search(r"(?m)^comment netplay %s\r?$" % label, text) is not None, "%s movie: comment netplay <address>" % n)
        alltext = "\n".join(open(m, errors="replace").read() for m in movies)
        subs = re.findall(r"(?m)^subtitle \d+ \S+: hello from P\d", alltext)
        check(len(subs) == players, "%s movie: chat subtitles (%s)" % (n, "; ".join(subs)))
        # The game started from the host's power-on: so does the movie (MMC1 battery as saveram).
        check(re.search(r"(?m)^savestate ", text) is None and re.search(r"(?m)^saveram ", text) is not None,
              "%s movie starts from power-on with saveram (no savestate)" % n)
        records.append([l.rstrip() for l in re.findall(r"(?m)^\|.*$", text)])
        if s.get("stateload") and len(movies) > 1:
            seg = open(movies[1], errors="replace").read()
            check(re.search(r"(?m)^savestate ", seg) is not None and
                  re.search(r"(?m)^comment author %s\r?$" % re.escape(names), seg) is not None,
                  "%s second movie segment after the host state load" % n)
    if len(records) > 1 and records[0]:
        cut = min(len(r) for r in records)
        same = all(r[:cut] == records[0][:cut] for r in records[1:])
        check(same and cut > 100, "movie input records identical on every peer (%d frames compared)" % cut)

    for k, peer in enumerate(peers):
        path = os.path.join(peer["dir"], "cfg", "sav", "netplay-test.sav")
        if peer["role"] == "host":
            check(os.path.exists(path) and os.path.getsize(path) == 8192, "host wrote its .sav")
        elif peer["sav"] is not None:
            now = open(path, "rb").read() if os.path.exists(path) else b""
            check(now == peer["sav"], "%s's own .sav untouched" % peer["nick"])
        else:
            others = glob.glob(os.path.join(peer["dir"], "cfg", "sav", "*.sav"))
            check(not others, "%s did not write a .sav (%s)" % (peer["nick"], others))
    if s.get("romtransfer"):
        for peer in peers:
            if not peer["norom"]:
                continue
            got = [f for f in glob.glob(os.path.join(peer["dir"], "cfg", "received", "*")) if os.path.isfile(f)]
            ok = len(got) == 1 and open(got[0], "rb").read() == ROM
            check(ok, "%s received the ROM into received/ (%s)" % (peer["nick"], [os.path.basename(g) for g in got]))
    if s["rollback"]:
        for k, lg in enumerate(logs):
            au = lg["audio"]
            wav = os.path.join(peers[k]["dir"], "netplay.wav")
            wav_samples = (os.path.getsize(wav) - 44) // 2 if os.path.exists(wav) else -1
            check(au is not None and au["samples"] > 0 and wav_samples == au["samples"] and au["silentOutput"] == 0,
                  "%s WAV holds only presented frames' sound (%d samples, %s)" % (peers[k]["nick"], wav_samples, au))
        rb = sum(lg["rollbacks"] for lg in logs)
        check(rb > 0, "rollback mode rolled back on mispredicted input (%d rollbacks in total)" % rb)
    conn = " | ".join(c for lg in logs for c in lg["connections"])
    if s.get("encryption") == "data":
        check("TLS" in conn and "plaintext gameplay" in conn, "Data encryption: TLS lobby, plaintext gameplay (%s)" % conn)
    elif s.get("encryption") == "all":
        check("TLS" in conn and "plaintext gameplay" not in conn, "All encryption: everything over (D)TLS (%s)" % conn)
    else:
        check("Plaintext" in conn and "TLS" not in conn, "no encryption: plaintext game connections (%s)" % conn)
    if s.get("stateload"):
        loads = [lg["stateloads"][0] if lg["stateloads"] else -1 for lg in logs]
        check(len(set(loads)) == 1 and loads[0] >= s["stateload"], "host state load applied at the same frame everywhere (%s)" % loads)


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    exe, out = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
    frames = int(os.environ.get("FK_E2E_FRAMES", "600"))
    timeout = int(os.environ.get("FK_E2E_TIMEOUT", "150"))
    wanted = sys.argv[3:]
    scenarios = [s for s in SCENARIOS if ((s["name"] in wanted) if wanted else not s.get("manual"))]
    os.makedirs(out, exist_ok=True)
    role = os.environ.get("FK_E2E_ROLE")
    if role:
        return run_single(exe, out, scenarios[0], role, frames, timeout)
    for s in scenarios:
        run(exe, out, s, frames, timeout)
    print("")
    print("ALL PASSED: %d checks" % total if fails == 0 else "FAILED: %d of %d checks" % (fails, total))
    return min(fails, 100)


if __name__ == "__main__":
    sys.exit(main())
