# Open Kaillera n02 core

The UDP Kaillera client core (server protocol `kcore/`, sockets `common/`)
from Open Kaillera n02 v0.5r1, as adapted in Snes9x++ (portable sockets and timers, bounds
checks on received data). License: MIT, see `LICENSE.txt` (Copyright (c) Open Kaillera Team
2003-2008); the notice must stay with these files.

FCEUXK changes: one portable code path on every OS (the Windows-only `errr.h` tracing and
`p2p_InitializeTime` timer of the original DLL build are not used), `n02_TickCount` instead of
a local `GetTickCount` (avoids the Windows API name), `const char *` debug callbacks everywhere.

The application callbacks the core calls (`kaillera_*_callback`, `p2p_*_callback`) and the
statistics counters of `stats.h` are defined in `../native.cpp`.

Peer-to-peer (`core/p2p_core.cpp`) is FCEUXK's own code (GPL-2.0-or-later) behind n02's
`p2p_core.h` API: it speaks the peer-to-peer wire protocol of the n02 v0.18 kailleraclient.dll
(described at the top of the file), which differs from v0.5r1's, so Qt FCEUXK and Windows
FCEUXK with the DLL play peer-to-peer games together. The v0.5r1 peer-to-peer core was removed.
