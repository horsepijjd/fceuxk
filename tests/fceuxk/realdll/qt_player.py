#!/usr/bin/env python3
"""One Qt FCEUXK player for mixed Win32/Qt Kaillera games (run_kaillera_realdll.ps1; run under xvfb-run).
qtplayer.py EXE DIR MODE NICK SPEED DISCONNECT_FRAME [PORT] [CHAT] [STATE_FRAME] [PLAYERS] [SAVINDEX] [ADDR]
MODE: server-join, server-create, host or join (n02 peer-to-peer on PORT; join connects to ADDR). Writes trace.txt, timing.txt, movies/ and stdout.log in DIR."""
import os
import subprocess
import sys
import zlib

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import kaillera_speed_e2e as sp  # noqa: E402

exe, d, mode, nick, speed, disc = sys.argv[1:7]
port = int(sys.argv[7]) if len(sys.argv) > 7 else 27888
chat = sys.argv[8] if len(sys.argv) > 8 else ""
state = int(sys.argv[9]) if len(sys.argv) > 9 else -1
players = int(sys.argv[10]) if len(sys.argv) > 10 else 2
savi = int(sys.argv[11]) if len(sys.argv) > 11 else 9
addr = sys.argv[12] if len(sys.argv) > 12 else "127.0.0.1"   # server, or the peer-to-peer host for mode join
rom = sp.big_rom()
title = "Kaillera Test [%08X]" % (zlib.crc32(rom) & 0xFFFFFFFF)
for sub in ("cfg/sav", "roms", "movies"):
    os.makedirs(os.path.join(d, sub), exist_ok=True)
open(os.path.join(d, "roms", "Kaillera Test.nes"), "wb").write(rom)
open(os.path.join(d, "cfg", "sav", "Kaillera Test.sav"), "wb").write(sp.big_sav(savi))
cfg = ["SDL.Sound = 0", "SDL.AutoDetectPAL = 0", "SDL.PAL = 0", "SDL.NewPPU = 0", "SDL.FkAutoMovieKaillera = 1",
       "SDL.FkAutoMovieDir = " + os.path.join(d, "movies"), "SDL.FkRecordChat = 1", "SDL.FkShowChat = 1"]
open(os.path.join(d, "cfg", "fceux.cfg"), "w").write("\n".join(cfg) + "\n")
spec = "mode=%s;addr=%s;port=%d;players=%d;speed=%s;game=%s;nick=%s;disconnect=%s;quitend=2" % (
    mode, addr, port, players, speed, title, nick, disc)
if chat:
    spec += ";chat=" + chat
if state >= 0:
    spec += ";state=%d" % state
env = dict(os.environ)
env.update({"FCEUX_CONFIG_DIR": os.path.join(d, "cfg"), "FCEUX_ROM_PATH": os.path.join(d, "roms"),
            "FCEUXK_KAILLERA_AUTO": spec, "FCEUXK_KAILLERA_TRACE": os.path.join(d, "trace.txt"),
            "FCEUXK_KAILLERA_TIMING": os.path.join(d, "timing.txt"), "FCEUXK_KAILLERA_TEST_INPUT": "4242",
            "QT_QPA_PLATFORM": "xcb", "SDL_AUDIODRIVER": "dummy"})
args = [exe] + ([os.path.join(d, "roms", "Kaillera Test.nes")] if mode in ("server-create", "host") else [])
p = subprocess.Popen(args, cwd=d, env=env, stdout=open(os.path.join(d, "stdout.log"), "w"), stderr=subprocess.STDOUT)
try:
    p.wait(timeout=900)
except subprocess.TimeoutExpired:
    p.kill()
print("qt player exit", p.returncode)
