// FCEUXK Qt native netplay dialogs: Network Play, Netplay Encryption, Advanced Encryption and
// Waiting Games, laid out like the Win32 dialogs (drivers/win/fk_netplay.rc).
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING); GPL-3.0-or-later when
// linked with wolfSSL. Dialog design ported from VirtuaNES-K's KDialogs.cpp by the same author.
//
// All functions run on the GUI thread. The dialogs are modeless and stay alive when closed (the
// session continues; Disconnect ends it). Widgets have object names (fkNet*) for the UI test.

#ifndef FK_QT_NETPLAY_DIALOG_H
#define FK_QT_NETPLAY_DIALOG_H

#include <string>

class QWidget;
class consoleWin_t;

void FkQtOpenNetplayDialog(QWidget *parent);
void FkQtOpenNetplayEncryptionDialog(QWidget *parent);
void FkQtOpenNetplayAdvancedDialog(QWidget *parent);
void FkQtOpenWaitingGamesDialog(QWidget *parent);
// An fceuxk:// join link: opens Network Play in Join mode with the link's address and transport
// filled in (the user presses Connect), or shows why the link is not valid.
void FkQtOpenNetplayLink(QWidget *parent, const std::string &link);

// A netglue event (FK_NetEventKind) posted by the listener in FkNetplay.cpp.
void FkQtNetDialogEvent(int kind, const std::string &text);
// Emulator lock held (any thread): captures the state the dialogs show, at most every 100 ms
// unless forced.
void FkQtNetUpdateSnapshot(bool force);

// UI test driver: FCEUXK_NETUI_SCRIPT=<file> runs the commands of the file against the dialogs
// (see FkNetplayDialog.cpp), FCEUXK_NETUI_LOG=<file> receives the results.
void FkQtNetUiTestInit(consoleWin_t *win);

#endif
