// FCEUXK Win32 glue for the core stream: ROM database resource, chat prompt input,
// Matterbridge and automatic movie dialogs, configuration.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// The dialogs and prompt handling are ported from Snes9x++ (win32/matterbridge_dialog.cpp,
// win32/chat_input.cpp) by the same author.

#include "common.h"
#include "main.h"
#include "input.h"
#include "fk_core.h"
#include "fk_core_res.h"
#include "fk_netplay.h"
#include "fk_kaillera.h"
#include "fk_chatui.h"
#include "fceuxk_resource.h"
#include "../../input.h"
#include "../../fceuxk/romdb.h"
#include "../../fceuxk/romcatalog.h"
#include "../../fceuxk/session.h"
#include "../../fceuxk/chat.h"
#include "../../fceuxk/automovie.h"
#include "../../fceuxk/matterbridge.h"
#include "../../fceuxk/selftest.h"

#include <shlobj.h>
#include <stdlib.h>
#include <string.h>
#include <string>

extern ButtConfig FCEUD_CommandMapping[EMUCMD_MAX];
extern bool replaceP2StartWithMicrophone;

// ---- ROM database: RCDATA resource -------------------------------------------------------------
const uint8_t *FK_RomDbBlob(size_t *size)
{
	*size = 0;
	HMODULE module = GetModuleHandle(NULL);
	HRSRC entry = FindResource(module, MAKEINTRESOURCE(IDR_FK_ROMDB), RT_RCDATA);
	if (!entry)
		return NULL;
	HGLOBAL resource = LoadResource(module, entry);
	const uint8_t *data = resource ? static_cast<const uint8_t *>(LockResource(resource)) : NULL;
	if (data)
		*size = SizeofResource(module, entry);
	return data;
}

// ---- configuration (fceux.cfg) -----------------------------------------------------------------
static int fkAutoMovieOffline = 0;
static int fkAutoMovieNative = 1;
static int fkAutoMovieKaillera = 1;
static int fkRecordChat = 1;
static int fkShowChat = 1;
static int fkChatWindow = 1;             // open the Chat window when a native netplay session starts
static int fkMatterbridgeEnabled = 0;    // saved only when no token is needed (tokens stay in memory)
static char *fkMatterbridgeUrl = NULL;
static char *fkMatterbridgeGateway = NULL;
static char *fkRomFolder = NULL;         // empty: FCEUX ROM directory, else "roms" beside the exe

CFGSTRUCT fkCoreConfig[] = {
	AC(fkAutoMovieOffline),
	AC(fkAutoMovieNative),
	AC(fkAutoMovieKaillera),
	AC(fkRecordChat),
	AC(fkShowChat),
	AC(fkChatWindow),
	AC(fkMatterbridgeEnabled),
	ACS(fkMatterbridgeUrl),
	ACS(fkMatterbridgeGateway),
	ACS(fkRomFolder),
	ENDCFGSTRUCT
};

static void SetConfigString(char *&slot, const std::string &value)
{
	if (slot)
		free(slot);
	slot = value.empty() ? NULL : _strdup(value.c_str());
}

static std::string ConfigString(const char *slot)
{
	return slot ? std::string(slot) : std::string();
}
// FCEUX's Win32 paths come from ANSI APIs; the FCEUXK core uses UTF-8.
static std::string AcpToUtf8(const std::string &s)
{
	if (s.empty())
		return s;
	int n = MultiByteToWideChar(CP_ACP, 0, s.data(), (int)s.size(), NULL, 0);
	std::wstring w(n > 0 ? n : 0, L'\0');
	if (n > 0)
		MultiByteToWideChar(CP_ACP, 0, s.data(), (int)s.size(), &w[0], n);
	int m = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), NULL, 0, NULL, NULL);
	std::string out(m > 0 ? m : 0, '\0');
	if (m > 0)
		WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &out[0], m, NULL, NULL);
	return out;
}

static std::string DefaultRomFolder(void)
{
	if (directory_names[0] && directory_names[0][0])
		return AcpToUtf8(directory_names[0]);
	return AcpToUtf8(BaseDirectory + "\\roms");
}

static void ApplyRomFolder(void)
{
	const std::string folder = ConfigString(fkRomFolder);
	FK_RomCatalogSetFolder(folder.empty() ? DefaultRomFolder() : folder);
	FK_RomCatalogSetCacheFile(AcpToUtf8(BaseDirectory + "\\rom-list.cache"));
}

static void ChatHotkey(void *);

void FK_CoreWinAfterConfigLoad(void)
{
	FK_AutoMovieSetEnabled(FK_AUTOMOVIE_OFFLINE, fkAutoMovieOffline != 0);
	FK_AutoMovieSetEnabled(FK_AUTOMOVIE_NATIVE, fkAutoMovieNative != 0);
	FK_AutoMovieSetEnabled(FK_AUTOMOVIE_KAILLERA, fkAutoMovieKaillera != 0);
	FK_ChatSetRecordToMovie(fkRecordChat != 0);
	FK_ChatSetShowOnScreen(fkShowChat != 0);
	FK_ChatSetAutoOpenWindow(fkChatWindow != 0);
	FK_ChatSetHotkeyHandler(ChatHotkey, NULL);

	FK_MatterbridgeConfig mb;
	if (fkMatterbridgeUrl && *fkMatterbridgeUrl)
		mb.url = fkMatterbridgeUrl;
	mb.gateway = ConfigString(fkMatterbridgeGateway);
	if (!FK_MatterbridgeSetup(mb, fkMatterbridgeEnabled != 0))
		FK_MatterbridgeSetup(mb, false);
	ApplyRomFolder();

	// Automated tests: FCEUXK_SELFTEST=<log file> runs the core self-test on the first frame.
	char log[MAX_PATH];
	DWORD n = GetEnvironmentVariableA("FCEUXK_SELFTEST", log, sizeof(log));
	if (n > 0 && n < sizeof(log))
		FK_SelfTestRequest(log);
}

// Session values never reach fceux.cfg: the user's own settings and input are swapped in
// while the file is written.
static int savedEoptions, savedInputType[3];
static bool savedMicrophone, inputSwapped, eoptionsSwapped;

void FK_CoreWinBeforeConfigSave(void)
{
	fkAutoMovieOffline = FK_AutoMovieGetEnabled(FK_AUTOMOVIE_OFFLINE);
	fkAutoMovieNative = FK_AutoMovieGetEnabled(FK_AUTOMOVIE_NATIVE);
	fkAutoMovieKaillera = FK_AutoMovieGetEnabled(FK_AUTOMOVIE_KAILLERA);
	fkRecordChat = FK_ChatGetRecordToMovie();
	fkShowChat = FK_ChatGetShowOnScreen();
	fkChatWindow = FK_ChatGetAutoOpenWindow();
	const FK_MatterbridgeConfig mb = FK_MatterbridgeGetConfig();
	SetConfigString(fkMatterbridgeUrl, mb.url);
	SetConfigString(fkMatterbridgeGateway, mb.gateway);
	fkMatterbridgeEnabled = FK_MatterbridgeIsEnabledByUser() && mb.token.empty();

	FK_SettingsBeginConfigSave();
	FK_SavedInput in;
	inputSwapped = FK_SessionGetSavedInput(&in);
	// Netplay and Kaillera games force "Run in background" on; the file keeps the user's choice.
	const bool bgRunForced = FK_NetWinForcedBackgroundRun() || FK_KailleraWinForcedBackgroundRun();
	eoptionsSwapped = inputSwapped || bgRunForced;
	if (eoptionsSwapped)
		savedEoptions = eoptions;
	if (bgRunForced)
		eoptions &= ~EO_BGRUN;
	if (inputSwapped)
	{
		memcpy(savedInputType, InputType, sizeof(savedInputType));
		savedMicrophone = replaceP2StartWithMicrophone;
		eoptions = in.fourscore ? (eoptions | EO_FOURSCORE) : (eoptions & ~EO_FOURSCORE);
		InputType[0] = in.port0;
		InputType[1] = in.port1;
		InputType[2] = in.portFC;
		replaceP2StartWithMicrophone = in.microphone;
	}
}

void FK_CoreWinAfterConfigSave(void)
{
	if (inputSwapped)
	{
		memcpy(InputType, savedInputType, sizeof(savedInputType));
		replaceP2StartWithMicrophone = savedMicrophone;
		inputSwapped = false;
	}
	if (eoptionsSwapped)
	{
		eoptions = savedEoptions;
		eoptionsSwapped = false;
	}
	FK_SettingsEndConfigSave();
}
// ---- chat prompt keyboard input ----------------------------------------------------------------
// The hotkey fires from DirectInput polling, but the key also produces a WM_CHAR; swallow that
// character (and its auto-repeats) so the prompt does not start with the hotkey's letter.
static UINT swallowScan = 0;
static DWORD swallowUntil = 0;
static BYTE pendingLeadByte = 0;   // first byte of a DBCS character from an ANSI WM_CHAR

static void ChatHotkey(void *)
{
	const ButtConfig &bc = FCEUD_CommandMapping[EMUCMD_FK_CHAT];
	swallowScan = 0;
	if (bc.NumC && bc.ButtType[0] == BUTTC_KEYBOARD)
	{
		swallowScan = bc.ButtonNum[0] & 0xFF;
		swallowUntil = GetTickCount() + 500;
	}
	pendingLeadByte = 0;
	FK_ChatPromptOpen();
}

static void PromptChar(HWND hWnd, WPARAM wParam)
{
	if (IsWindowUnicode(hWnd))
	{
		static WCHAR highSurrogate = 0;
		const WCHAR c = (WCHAR)wParam;
		if (c >= 0xD800 && c <= 0xDBFF) { highSurrogate = c; return; }
		if (c >= 0xDC00 && c <= 0xDFFF)
		{
			if (highSurrogate)
				FK_ChatPromptChar(0x10000 + ((highSurrogate - 0xD800) << 10) + (c - 0xDC00));
			highSurrogate = 0;
			return;
		}
		highSurrogate = 0;
		FK_ChatPromptChar(c);
		return;
	}
	// ANSI window: convert from the active code page (two messages for a DBCS character).
	char bytes[2];
	int count = 0;
	const BYTE b = (BYTE)wParam;
	if (pendingLeadByte)
	{
		bytes[0] = (char)pendingLeadByte;
		bytes[1] = (char)b;
		count = 2;
		pendingLeadByte = 0;
	}
	else if (IsDBCSLeadByte(b))
	{
		pendingLeadByte = b;
		return;
	}
	else
	{
		bytes[0] = (char)b;
		count = 1;
	}
	WCHAR wide[2];
	const int n = MultiByteToWideChar(CP_ACP, 0, bytes, count, wide, 2);
	for (int i = 0; i < n; i++)
		FK_ChatPromptChar(wide[i]);
}

bool FK_CoreWinKeyMessage(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	if (!FK_ChatPromptActive())
		return false;
	const UINT scan = (UINT)((lParam >> 16) & 0xFF);
	switch (msg)
	{
	case WM_KEYDOWN:
	case WM_SYSKEYDOWN:
		if (wParam == VK_RETURN)
			FK_ChatPromptEnter();
		else if (wParam == VK_ESCAPE)
			FK_ChatPromptEscape();
		else if (wParam == VK_BACK)
			FK_ChatPromptBackspace();
		else if (wParam == VK_DELETE)
			FK_ChatPromptClear();
		return true;   // no menu activation or other key handling while typing
	case WM_KEYUP:
	case WM_SYSKEYUP:
		if (scan == swallowScan)
			swallowScan = 0;
		return true;
	case WM_CHAR:
	case WM_SYSCHAR:
		if (swallowScan && scan == swallowScan && ((lParam & (1 << 30)) || GetTickCount() < swallowUntil))
			return true;   // the chat hotkey's own character
		swallowScan = 0;
		if (wParam == '\r' || wParam == '\b' || wParam == 27 || wParam == '\n' || wParam == '\t')
			return true;
		PromptChar(hWnd, wParam);
		return true;
	default:
		return false;
	}
}
// ---- dialogs ---------------------------------------------------------------------------------
static std::string GetDlgTextUtf8(HWND dlg, int id)
{
	WCHAR buf[1024];
	GetDlgItemTextW(dlg, id, buf, 1024);
	int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, NULL, 0, NULL, NULL);
	std::string out(n > 1 ? n - 1 : 0, '\0');
	if (n > 1)
		WideCharToMultiByte(CP_UTF8, 0, buf, -1, &out[0], n, NULL, NULL);
	return out;
}

static void SetDlgTextUtf8(HWND dlg, int id, const std::string &text)
{
	int n = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, NULL, 0);
	std::wstring w(n > 0 ? n : 1, L'\0');
	if (n > 0)
		MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, &w[0], n);
	SetDlgItemTextW(dlg, id, w.c_str());
}

static const UINT_PTR kStatusTimer = 46199;

static const char *ModeText(void)
{
	if (!FK_MatterbridgeSupported())
		return "Not available in this build.";
	switch (FK_MatterbridgeCurrentMode())
	{
	case FK_MATTERBRIDGE_OFFLINE: return "Mode: offline play.";
	case FK_MATTERBRIDGE_HOST: return "Mode: native netplay host (relays every player's chat).";
	default: return "Not used in this game (Kaillera or native netplay guest).";
	}
}

static INT_PTR CALLBACK MatterbridgeProc(HWND dlg, UINT msg, WPARAM wParam, LPARAM)
{
	switch (msg)
	{
	case WM_INITDIALOG:
	{
		const FK_MatterbridgeConfig cfg = FK_MatterbridgeGetConfig();
		SendDlgItemMessage(dlg, IDC_FK_MB_URL, EM_SETLIMITTEXT, 500, 0);
		SendDlgItemMessage(dlg, IDC_FK_MB_GATEWAY, EM_SETLIMITTEXT, 120, 0);
		SendDlgItemMessage(dlg, IDC_FK_MB_TOKEN, EM_SETLIMITTEXT, 250, 0);
		SetDlgTextUtf8(dlg, IDC_FK_MB_URL, cfg.url);
		SetDlgTextUtf8(dlg, IDC_FK_MB_GATEWAY, cfg.gateway);
		SetDlgTextUtf8(dlg, IDC_FK_MB_TOKEN, cfg.token);
		CheckDlgButton(dlg, IDC_FK_MB_ENABLE, FK_MatterbridgeIsEnabledByUser() ? BST_CHECKED : BST_UNCHECKED);
		SetDlgItemTextA(dlg, IDC_FK_MB_MODE, ModeText());
		SetDlgItemTextA(dlg, IDC_FK_MB_STATUS, FK_MatterbridgeStatus().c_str());
		if (!FK_MatterbridgeSupported())
			EnableWindow(GetDlgItem(dlg, IDC_FK_MB_ENABLE), FALSE);
		SetTimer(dlg, kStatusTimer, 250, NULL);
		return TRUE;
	}
	case WM_TIMER:
		if (wParam != kStatusTimer)
			return FALSE;
		SetDlgItemTextA(dlg, IDC_FK_MB_MODE, ModeText());
		SetDlgItemTextA(dlg, IDC_FK_MB_STATUS, FK_MatterbridgeStatus().c_str());
		return TRUE;
	case WM_COMMAND:
		switch (LOWORD(wParam))
		{
		case IDCANCEL:
			KillTimer(dlg, kStatusTimer);
			EndDialog(dlg, IDCANCEL);
			return TRUE;
		case IDOK:
		case IDC_FK_MB_APPLY:
		{
			FK_MatterbridgeConfig cfg;
			cfg.url = GetDlgTextUtf8(dlg, IDC_FK_MB_URL);
			cfg.gateway = GetDlgTextUtf8(dlg, IDC_FK_MB_GATEWAY);
			cfg.token = GetDlgTextUtf8(dlg, IDC_FK_MB_TOKEN);
			const bool enable = IsDlgButtonChecked(dlg, IDC_FK_MB_ENABLE) == BST_CHECKED;
			if (!FK_MatterbridgeSetup(cfg, enable))
			{
				MessageBoxA(dlg, "Enter an HTTP or HTTPS API URL and a gateway name. The optional token must contain no spaces.",
					"Matterbridge", MB_OK | MB_ICONWARNING);
				return TRUE;
			}
			if (LOWORD(wParam) == IDOK)
			{
				KillTimer(dlg, kStatusTimer);
				EndDialog(dlg, IDOK);
			}
			return TRUE;
		}
		}
		break;
	}
	return FALSE;
}
static void BrowseRomFolder(HWND dlg)
{
	WCHAR path[MAX_PATH] = L"";
	BROWSEINFOW bi;
	memset(&bi, 0, sizeof(bi));
	bi.hwndOwner = dlg;
	bi.pszDisplayName = path;
	bi.lpszTitle = L"ROM folder for the Kaillera game list and netplay";
	bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
	LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
	if (!pidl)
		return;
	if (SHGetPathFromIDListW(pidl, path))
		SetDlgItemTextW(dlg, IDC_FK_AM_ROMDIR, path);
	CoTaskMemFree(pidl);
}

static INT_PTR CALLBACK AutoMoviesProc(HWND dlg, UINT msg, WPARAM wParam, LPARAM)
{
	switch (msg)
	{
	case WM_INITDIALOG:
		CheckDlgButton(dlg, IDC_FK_AM_OFFLINE, FK_AutoMovieGetEnabled(FK_AUTOMOVIE_OFFLINE) ? BST_CHECKED : BST_UNCHECKED);
		CheckDlgButton(dlg, IDC_FK_AM_NATIVE, FK_AutoMovieGetEnabled(FK_AUTOMOVIE_NATIVE) ? BST_CHECKED : BST_UNCHECKED);
		CheckDlgButton(dlg, IDC_FK_AM_KAILLERA, FK_AutoMovieGetEnabled(FK_AUTOMOVIE_KAILLERA) ? BST_CHECKED : BST_UNCHECKED);
		CheckDlgButton(dlg, IDC_FK_AM_CHAT, FK_ChatGetRecordToMovie() ? BST_CHECKED : BST_UNCHECKED);
		CheckDlgButton(dlg, IDC_FK_AM_SHOW_CHAT, FK_ChatGetShowOnScreen() ? BST_CHECKED : BST_UNCHECKED);
		CheckDlgButton(dlg, IDC_FK_AM_CHAT_WINDOW, FK_ChatGetAutoOpenWindow() ? BST_CHECKED : BST_UNCHECKED);
		SetDlgTextUtf8(dlg, IDC_FK_AM_ROMDIR, ConfigString(fkRomFolder));
		SetDlgTextUtf8(dlg, IDC_FK_AM_FOLDER, "Movies are saved in: " + AcpToUtf8(FCEU_GetPath(FCEUMKF_MOVIE)));
		return TRUE;
	case WM_COMMAND:
		switch (LOWORD(wParam))
		{
		case IDC_FK_AM_ROMDIR_BROWSE:
			BrowseRomFolder(dlg);
			return TRUE;
		case IDOK:
			FK_AutoMovieSetEnabled(FK_AUTOMOVIE_OFFLINE, IsDlgButtonChecked(dlg, IDC_FK_AM_OFFLINE) == BST_CHECKED);
			FK_AutoMovieSetEnabled(FK_AUTOMOVIE_NATIVE, IsDlgButtonChecked(dlg, IDC_FK_AM_NATIVE) == BST_CHECKED);
			FK_AutoMovieSetEnabled(FK_AUTOMOVIE_KAILLERA, IsDlgButtonChecked(dlg, IDC_FK_AM_KAILLERA) == BST_CHECKED);
			FK_ChatSetRecordToMovie(IsDlgButtonChecked(dlg, IDC_FK_AM_CHAT) == BST_CHECKED);
			FK_ChatSetShowOnScreen(IsDlgButtonChecked(dlg, IDC_FK_AM_SHOW_CHAT) == BST_CHECKED);
			FK_ChatSetAutoOpenWindow(IsDlgButtonChecked(dlg, IDC_FK_AM_CHAT_WINDOW) == BST_CHECKED);
			SetConfigString(fkRomFolder, GetDlgTextUtf8(dlg, IDC_FK_AM_ROMDIR));
			ApplyRomFolder();
			EndDialog(dlg, IDOK);
			return TRUE;
		case IDCANCEL:
			EndDialog(dlg, IDCANCEL);
			return TRUE;
		}
		break;
	}
	return FALSE;
}

bool FK_CoreWinCommand(HWND hWnd, WORD id)
{
	switch (id)
	{
	case ID_FK_SEND_CHAT:
		swallowScan = 0;
		FK_ChatPromptOpen();
		return true;
	case ID_FK_CHAT_WINDOW:
		FK_ChatWinShow(true);
		return true;
	case ID_FK_MATTERBRIDGE:
		DialogBox(fceu_hInstance, MAKEINTRESOURCE(IDD_FK_MATTERBRIDGE), hWnd, MatterbridgeProc);
		return true;
	case ID_FK_AUTO_MOVIES:
		DialogBox(fceu_hInstance, MAKEINTRESOURCE(IDD_FK_AUTO_MOVIES), hWnd, AutoMoviesProc);
		return true;
	default:
		return false;
	}
}
