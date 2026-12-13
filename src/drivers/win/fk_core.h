// FCEUXK Win32 glue for the core stream: chat prompt keyboard input, Netplay menu commands
// (Send Chat, Chat Window, Matterbridge..., Automatic Movies and Chat...) and the core options in fceux.cfg.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).

#ifndef FK_CORE_WIN_H
#define FK_CORE_WIN_H

#include <windows.h>
#include "../common/config.h"

// fceux.cfg entries (embedded in config.cpp's table with ADDCFGSTRUCT).
extern CFGSTRUCT fkCoreConfig[];

// config.cpp: after LoadFCEUConfig, and around SaveFCEUConfig.
void FK_CoreWinAfterConfigLoad(void);
void FK_CoreWinBeforeConfigSave(void);
void FK_CoreWinAfterConfigSave(void);

// window.cpp: WM_COMMAND for the core's Netplay menu items. True if handled.
bool FK_CoreWinCommand(HWND hWnd, WORD id);
// window.cpp: keyboard messages of the main window. True if the chat prompt consumed it.
bool FK_CoreWinKeyMessage(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

#endif
