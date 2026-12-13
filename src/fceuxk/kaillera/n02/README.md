# Open Kaillera n02 core

The UDP Kaillera client core (server protocol `kcore/`, peer-to-peer `core/`, sockets `common/`)
from Open Kaillera n02 v0.5r1, as adapted in Snes9x++ (portable sockets and timers, bounds
checks on received data). License: MIT, see `LICENSE.txt` (Copyright (c) Open Kaillera Team
2003-2008); the notice must stay with these files.

FCEUXK changes: one portable code path on every OS (the Windows-only `errr.h` tracing and
`p2p_InitializeTime` timer of the original DLL build are not used), `n02_TickCount` instead of
a local `GetTickCount` (avoids the Windows API name), `const char *` debug callbacks everywhere.

The application callbacks the core calls (`kaillera_*_callback`, `p2p_*_callback`) and the
statistics counters of `stats.h` are defined in `../native.cpp`.
