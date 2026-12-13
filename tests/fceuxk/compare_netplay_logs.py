#!/usr/bin/env python3
"""Compares FCEUXK netplay self-test logs (FCEUXK_NETTEST) of peers that ran in one session, for
example a Win32 peer (run_netplay_peer.ps1) and a Qt peer (netplay_qt_e2e.py with FK_E2E_ROLE).

Usage: compare_netplay_logs.py FRAMES LOG LOG [LOG ...]
Checks that every log finished (DONE, EXIT 0), that the RAM hash, pads and active mask of every
frame below FRAMES are identical in every log, and that the chat lines arrived at the same frame.
Exit code 0 = in sync.
"""
import re
import sys


def read(path):
    frames, chat, done, code, stats = {}, [], False, None, ""
    for line in open(path, errors="replace"):
        line = line.rstrip("\r\n")
        m = re.match(r"^F (\d+) (\S+ \S+ \S+)$", line)
        if m:
            frames[int(m.group(1))] = m.group(2)
        elif line.startswith("CHAT "):
            chat.append(line[5:])
        elif line.startswith("DONE"):
            done, stats = True, line
        elif line.startswith("EXIT "):
            code = int(line.split()[1])
    return frames, chat, done, code, stats


def main():
    if len(sys.argv) < 4:
        print(__doc__)
        return 2
    count = int(sys.argv[1])
    logs = [(p, read(p)) for p in sys.argv[2:]]
    bad = 0
    for path, (frames, chat, done, code, stats) in logs:
        ok = done and code == 0
        print("%s: %s %d frames, %s, exit %s" % ("PASS" if ok else "FAIL", path, len(frames), stats or "not done", code))
        bad += not ok
    ref_path, ref = logs[0]
    for path, other in logs[1:]:
        missing = sum(1 for f in range(count) if f not in ref[0] or f not in other[0])
        diff = [f for f in range(count) if f in ref[0] and f in other[0] and ref[0][f] != other[0][f]]
        ok = missing == 0 and not diff
        detail = " first at %d: %s vs %s" % (diff[0], ref[0][diff[0]], other[0][diff[0]]) if diff else ""
        print("%s: %s matches %s for %d frames (missing %d, different %d%s)"
              % ("PASS" if ok else "FAIL", path, ref_path, count, missing, len(diff), detail))
        bad += not ok
        ok = other[1] == ref[1] and len(ref[1]) > 0
        print("%s: chat at the same frames (%s)" % ("PASS" if ok else "FAIL", "; ".join(ref[1])))
        bad += not ok
    distinct = len(set(v.split()[0] for v in ref[0].values()))
    ok = distinct > count / 2
    print("%s: RAM hashes change from frame to frame (%d distinct)" % ("PASS" if ok else "FAIL", distinct))
    bad += not ok
    return bad


if __name__ == "__main__":
    sys.exit(main())
