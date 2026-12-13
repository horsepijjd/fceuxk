// FCEUXK Qt Kaillera dialog (native n02 client): Servers (favorites, master list, waiting games),
// Peer-to-Peer, Lobby (chat, users, games) and Game Room.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// Ported from Snes9x++ qt/src/KailleraDialog.hpp (same author).
//
// The dialog calls FK_KNSetInfos with appName FCEUXK_KAILLERA_APP_NAME, the titles of the ROM
// catalog (FK_RomCatalogList) as the game list, and the callbacks installed here. The Kaillera
// integration (per-frame sync, ROM loading on gameCallback) installs its callbacks with
// FkQtKailleraSetCallbacks; until then a game start is reported and ended.

#ifndef FK_QT_KAILLERA_DIALOG_H
#define FK_QT_KAILLERA_DIALOG_H

#include "../../fceuxk/kaillera/native.h"

// Only the callback members are used (appName and gameList come from the dialog). Call on the
// GUI thread; takes effect immediately if the client is running.
void FkQtKailleraSetCallbacks(const FK_KailleraInfos &callbacks);
// Rescans the ROM folder in the background and updates the game list.
void FkQtKailleraRefreshGameList(void);

#endif
