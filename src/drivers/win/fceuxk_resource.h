// FCEUXK Win32 resource identifiers.
// Kept apart from resource.h so FCEUXK modules can add resources without
// renumbering FCEUX's own identifiers. Each module owns one range.
//
//   46000-46099  Netplay menu and shared commands (this file)
//   46100-46399  Session, chat, Matterbridge and automatic movie dialogs
//                (46150-46159 Chat window, fk_chatui_res.h)
//   46400-46499  Advanced AVI options
//   46500-46699  Kaillera
//   46700-47499  Native netplay, encryption and waiting games dialogs

#ifndef FCEUXK_RESOURCE_H
#define FCEUXK_RESOURCE_H

#define ID_FK_NETPLAY                   46001
#define ID_FK_KAILLERA                  46002
#define ID_FK_WAITING_GAMES             46003
#define ID_FK_ENCRYPTION                46004
#define ID_FK_SEND_CHAT                 46006
#define ID_FK_MATTERBRIDGE              46007
#define ID_FK_AUTO_MOVIES               46008
#define ID_FK_DISCONNECT                46009
#define ID_FK_CHAT_WINDOW               46010
#define ID_FK_AVI_ADVANCED              46020

#endif
