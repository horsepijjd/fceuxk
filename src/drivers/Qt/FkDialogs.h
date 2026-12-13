// FCEUXK Qt dialogs of the Netplay menu: Matterbridge, Automatic Movies and Chat, Kaillera.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).

#ifndef FK_QT_DIALOGS_H
#define FK_QT_DIALOGS_H

class QWidget;

// Modal dialogs (Netplay > Matterbridge..., Netplay > Automatic Movies and Chat...).
void FkQtOpenMatterbridgeDialog(QWidget *parent);
void FkQtOpenAutoMoviesDialog(QWidget *parent);

// Netplay > Kaillera... (drivers/Qt/FkKailleraDialog.cpp; native n02 client). Modeless.
bool FkQtKailleraAvailable(void);
void FkQtOpenKailleraDialog(QWidget *parent);

#endif
