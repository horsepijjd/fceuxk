// FCEUXK Win32 native netplay: Network Play (FCEUX's NETMOO dialog, reworked for the FCEUXK
// protocol), Netplay Encryption, Advanced Encryption and Waiting Games, options in fceux.cfg,
// and the main-loop glue for src/fceuxk/netglue.h.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING); GPL-3.0-or-later when
// linked with wolfSSL. Dialog design ported from VirtuaNES-K's KDialogs.cpp by the same author.

#include "common.h"
#include "main.h"
#include "window.h"
#include "fk_netplay.h"
#include "fk_netplay_res.h"
#include "fceuxk_resource.h"
#include "../../fceu.h"
#include "../../fceuxk/netglue.h"
#include "../../fceuxk/session.h"
#include "../../fceuxk/chat.h"

#include <commdlg.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <thread>
#include <vector>

using namespace fceuxk::net;

extern HWND hAppWnd;
extern int eoptions;
void FCEUD_UpdateInput(void);   // input.cpp
void _updateWindow(void);       // main.cpp

HWND netwin = 0;

// ---- fceux.cfg -------------------------------------------------------------------------------------
// Strings are UTF-8 (certificate paths too; older builds stored those as ANSI, see CertificatePath).
static int fkNetHost = 1;
static char *fkNetAddress = NULL;
static int fkNetPort = kDefaultPort;
static char *fkNetNick = NULL;
static int fkNetSpectate = 0;
static int fkNetLateJoin = 0;
static int fkNetRollback = 0;
static int fkNetMaxPlayers = 2;
static int fkNetRomTransfer = 0;
static int fkNetStateTransfer = 1;
static int fkNetUdp = 0;
static int fkNetStartState = 0;
static int fkNetSpectators = 1;
static int fkNetSameDelay = 1;
static int fkNetHostDelay = -1;
static int fkNetGuestDelay = -1;
static int fkNetEncryption = 0;
static int fkNetForceEncryption = 0;
static int fkNetCiphers = 0;         // 2 bits per cipher (net::Cipher order): 0 Allow, 1 Prefer, 2 Disallow
static int fkNetGroups = 0;          // 2 bits per group (net::Group order)
static char *fkNetCertificate = NULL;
static char *fkNetPrivateKey = NULL;
static int fkNetCertFallback = 1;
static char *fkNetDirectory = NULL;
static int fkNetDirectoryTls = 1;
static int fkNetListGame = 0;

CFGSTRUCT NetplayConfig[] = {
	AC(fkNetHost),
	ACS(fkNetAddress),
	AC(fkNetPort),
	ACS(fkNetNick),
	AC(fkNetSpectate),
	AC(fkNetLateJoin),
	AC(fkNetRollback),
	AC(fkNetMaxPlayers),
	AC(fkNetRomTransfer),
	AC(fkNetStateTransfer),
	AC(fkNetUdp),
	AC(fkNetStartState),
	AC(fkNetSpectators),
	AC(fkNetSameDelay),
	AC(fkNetHostDelay),
	AC(fkNetGuestDelay),
	AC(fkNetEncryption),
	AC(fkNetForceEncryption),
	AC(fkNetCiphers),
	AC(fkNetGroups),
	ACS(fkNetCertificate),
	ACS(fkNetPrivateKey),
	AC(fkNetCertFallback),
	ACS(fkNetDirectory),
	AC(fkNetDirectoryTls),
	AC(fkNetListGame),
	ENDCFGSTRUCT
};

static std::string Cfg(const char *slot)
{
	return slot ? std::string(slot) : std::string();
}

static void SetCfg(char *&slot, const std::string &value)
{
	if (slot)
		free(slot);
	slot = value.empty() ? NULL : _strdup(value.c_str());
}

static int Clamp(int v, int lo, int hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

static Choice ChoiceAt(int packed, int index)
{
	const int v = (packed >> (2 * index)) & 3;
	return v == 1 ? Choice::Prefer : v == 2 ? Choice::Disallow : Choice::Allow;
}

static void SetChoiceAt(int &packed, int index, int choice)
{
	packed = (packed & ~(3 << (2 * index))) | ((Clamp(choice, 0, 2)) << (2 * index));
}

static std::string CertificatePath(const char *slot);

static EncryptionSettings EncryptionFromConfig(void)
{
	EncryptionSettings e;
	e.level = (Encryption)Clamp(fkNetEncryption, 0, 2);
	e.force = fkNetForceEncryption != 0;
	for (int i = 0; i < kCipherCount; i++)
		e.ciphers[i] = ChoiceAt(fkNetCiphers, i);
	for (int i = 0; i < kGroupCount; i++)
		e.groups[i] = ChoiceAt(fkNetGroups, i);
	e.certificateFile = CertificatePath(fkNetCertificate);
	e.privateKeyFile = CertificatePath(fkNetPrivateKey);
	if (e.privateKeyFile.empty())
		e.privateKeyFile = e.certificateFile;
	e.fallbackToGeneratedCertificate = fkNetCertFallback != 0;
	return e;
}

// ---- text helpers ----------------------------------------------------------------------------------
static std::wstring Wide(const std::string &utf8, UINT cp = CP_UTF8)
{
	int n = MultiByteToWideChar(cp, 0, utf8.c_str(), -1, NULL, 0);
	std::wstring w(n > 0 ? n : 1, L'\0');
	if (n > 0)
		MultiByteToWideChar(cp, 0, utf8.c_str(), -1, &w[0], n);
	w.resize(wcslen(w.c_str()));
	return w;
}

static std::string Narrow(const std::wstring &w, UINT cp = CP_UTF8)
{
	int n = WideCharToMultiByte(cp, 0, w.c_str(), -1, NULL, 0, NULL, NULL);
	std::string s(n > 0 ? n : 1, '\0');
	if (n > 0)
		WideCharToMultiByte(cp, 0, w.c_str(), -1, &s[0], n, NULL, NULL);
	s.resize(strlen(s.c_str()));
	return s;
}

static std::string AcpToUtf8(const std::string &s) { return Narrow(Wide(s, CP_ACP)); }
static std::string Utf8ToAcp(const std::string &s) { return Narrow(Wide(s), CP_ACP); }

// Certificate paths are stored as UTF-8. Older builds stored ANSI paths; those are converted.
static std::string CertificatePath(const char *slot)
{
	if (!slot || !*slot)
		return std::string();
	if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, slot, -1, NULL, 0) > 0)
		return slot;
	return AcpToUtf8(slot);
}

static std::string GetText(HWND dlg, int id)
{
	HWND item = GetDlgItem(dlg, id);
	if (!item)
		return std::string();
	const int len = GetWindowTextLengthW(item);
	std::wstring w(len + 1, L'\0');
	GetWindowTextW(item, &w[0], len + 1);
	w.resize(wcslen(w.c_str()));
	return Narrow(w);
}

static void SetText(HWND dlg, int id, const std::string &utf8)
{
	HWND item = GetDlgItem(dlg, id);
	if (!item)
		return;
	const std::wstring w = Wide(utf8);
	const int len = GetWindowTextLengthW(item);
	std::wstring old(len + 1, L'\0');
	GetWindowTextW(item, &old[0], len + 1);
	old.resize(wcslen(old.c_str()));
	if (old != w)
		SetWindowTextW(item, w.c_str());
}

static bool Checked(HWND dlg, int id) { return IsDlgButtonChecked(dlg, id) == BST_CHECKED; }
static void Check(HWND dlg, int id, bool on) { CheckDlgButton(dlg, id, on ? BST_CHECKED : BST_UNCHECKED); }
static void Enable(HWND dlg, int id, bool on)
{
	HWND item = GetDlgItem(dlg, id);
	if (item && (IsWindowEnabled(item) != 0) != on)
		EnableWindow(item, on ? TRUE : FALSE);
}
static LRESULT Item(HWND dlg, int id, UINT msg, WPARAM w, LPARAM l) { return SendDlgItemMessage(dlg, id, msg, w, l); }

// ---- windows -----------------------------------------------------------------------------------------
static HWND securityWin = 0, advancedWin = 0, directoryWin = 0;
static const UINT_PTR kTimer = 46790;
static const UINT kListDone = WM_APP + 0x4670;

struct Listed
{
	std::vector<ListedGame> games;
	std::string error;
	bool ok;
};

static std::vector<ListedGame> listedGames;
static std::string listedAddress, listedFingerprint;
static int listedTransport = -1;
static std::thread listThread;
static bool listing = false;
static bool bgRunForced = false;
static bool initialized = false;
static bool trustOpen = false;

bool FK_NetWinForcedBackgroundRun(void)
{
	return bgRunForced;
}

static void UpdateNetwin(void);
static void UpdateSecurity(void);
static void UpdateAdvanced(void);
static void UpdateDirectory(void);

static void AppendChat(const std::string &line)
{
	if (!netwin)
		return;
	HWND log = GetDlgItem(netwin, IDC_FKN_CHAT_LOG);
	int len = GetWindowTextLengthW(log);
	if (len > 24000)
	{
		SendMessageW(log, EM_SETSEL, 0, 8000);
		SendMessageW(log, EM_REPLACESEL, FALSE, (LPARAM)L"");
		len = GetWindowTextLengthW(log);
	}
	const std::wstring w = (len ? L"\r\n" : L"") + Wide(line);
	SendMessageW(log, EM_SETSEL, len, len);
	SendMessageW(log, EM_REPLACESEL, FALSE, (LPARAM)w.c_str());
	SendMessageW(log, EM_SCROLLCARET, 0, 0);
}

static void SetStatus(const std::string &text)
{
	if (netwin)
		SetText(netwin, IDC_FKN_STATUS, text);
}

// ---- glue callbacks ----------------------------------------------------------------------------------
static bool LoadRom(const std::string &path, void *)
{
	const std::string acp = Utf8ToAcp(path);
	return ALoad(acp.c_str()) && GameInfo;
}

static void Listener(FK_NetEventKind kind, const std::string &text, void *)
{
	switch (kind)
	{
	case FK_NET_EVENT_LOBBY:
		break;
	case FK_NET_EVENT_CHAT:
		AppendChat(text);
		break;
	case FK_NET_EVENT_STATUS:
		AppendChat("* " + text);
		SetStatus(text);
		break;
	case FK_NET_EVENT_TRUST:
	{
		Session *s = FK_NetSession();
		if (!s || trustOpen)
			break;
		trustOpen = true;
		const std::string prompt = "The host's custom certificate could not be verified. Continue for this session?\n\n"
			"Certificate fingerprint\n" + text;
		const int answer = MessageBoxW(netwin ? netwin : hAppWnd, Wide(prompt).c_str(), L"Network Play",
			MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING);
		trustOpen = false;
		if ((s = FK_NetSession()) != NULL)
			s->ConfirmFingerprint(answer == IDYES);
		break;
	}
	case FK_NET_EVENT_STARTED:
		// A peer that stops in the background would stall everyone.
		bgRunForced = !(eoptions & EO_BGRUN);
		eoptions |= EO_BGRUN;
		AppendChat("* The game started.");
		if (netwin && GetForegroundWindow() == netwin)
			SetForegroundWindow(hAppWnd);
		break;
	case FK_NET_EVENT_ENDED:
		if (bgRunForced)
			eoptions &= ~EO_BGRUN;
		bgRunForced = false;
		AppendChat("* " + text);
		SetStatus(text);
		break;
	}
	UpdateNetwin();
	UpdateSecurity();
	UpdateAdvanced();
	UpdateDirectory();
}

static void InitGlue(void)
{
	if (initialized)
		return;
	initialized = true;
	if (fkNetNick && *fkNetNick && FK_GetNetplayNickname().empty())
		FK_SetNetplayNickname(fkNetNick);
	FK_NetSetListener(Listener, NULL);
	FK_NetSetRomLoader(LoadRom, NULL);
	FK_NetSetReceivedFolder(AcpToUtf8(BaseDirectory + "\\received"));
	FK_NetTestRequestFromEnvironment();
}

// ---- Network Play ------------------------------------------------------------------------------------
static int MaxPlayers(HWND dlg)
{
	const LRESULT sel = Item(dlg, IDC_FKN_MAX_PLAYERS, CB_GETCURSEL, 0, 0);
	return sel >= 0 && sel <= 2 ? (int)sel + 2 : 2;
}

static int ChosenDelay(HWND dlg)
{
	const LRESULT sel = Item(dlg, IDC_FKN_DELAY, CB_GETCURSEL, 0, 0);
	return sel <= 0 ? -1 : Clamp((int)sel - 1, 0, kMaxDelay);
}

static void ShowDelay(HWND dlg, int delay)
{
	Item(dlg, IDC_FKN_DELAY, CB_SETCURSEL, delay < 0 ? 0 : Clamp(delay, 0, kMaxDelay) + 1, 0);
}

static void InitNetwin(HWND dlg)
{
	CheckRadioButton(dlg, IDC_FKN_HOST, IDC_FKN_JOIN, fkNetHost ? IDC_FKN_HOST : IDC_FKN_JOIN);
	Item(dlg, IDC_FKN_NICK, EM_SETLIMITTEXT, kNickLimit, 0);
	Item(dlg, IDC_FKN_ADDRESS, EM_SETLIMITTEXT, 255, 0);
	Item(dlg, IDC_FKN_PORT, EM_SETLIMITTEXT, 5, 0);
	Item(dlg, IDC_FKN_CHAT_INPUT, EM_SETLIMITTEXT, kChatLimit, 0);
	SetDlgItemInt(dlg, IDC_FKN_PORT, Clamp(fkNetPort, 1024, 65535), FALSE);
	SetText(dlg, IDC_FKN_ADDRESS, Cfg(fkNetAddress));
	std::string nick = FK_GetNetplayNickname();
	if (nick.empty())
		nick = Cfg(fkNetNick);
	SetText(dlg, IDC_FKN_NICK, nick);
	for (int p = 2; p <= kMaxPlayers; p++)
	{
		char text[4] = { (char)('0' + p), 0 };
		Item(dlg, IDC_FKN_MAX_PLAYERS, CB_ADDSTRING, 0, (LPARAM)text);
	}
	Item(dlg, IDC_FKN_MAX_PLAYERS, CB_SETCURSEL, Clamp(fkNetMaxPlayers, 2, kMaxPlayers) - 2, 0);
	Item(dlg, IDC_FKN_PROTOCOL, CB_ADDSTRING, 0, (LPARAM)"TCP");
	Item(dlg, IDC_FKN_PROTOCOL, CB_ADDSTRING, 0, (LPARAM)"UDP");
	Item(dlg, IDC_FKN_PROTOCOL, CB_SETCURSEL, fkNetUdp ? 1 : 0, 0);
	Item(dlg, IDC_FKN_DELAY, CB_ADDSTRING, 0, (LPARAM)"Auto");
	for (int n = 0; n <= kMaxDelay; n++)
	{
		char text[24];
		sprintf(text, "%d %s", n, n == 1 ? "frame" : "frames");
		Item(dlg, IDC_FKN_DELAY, CB_ADDSTRING, 0, (LPARAM)text);
	}
	ShowDelay(dlg, fkNetHost ? fkNetHostDelay : fkNetGuestDelay);
	Check(dlg, IDC_FKN_SPECTATE, fkNetSpectate != 0);
	Check(dlg, IDC_FKN_LATE_JOIN, fkNetLateJoin != 0);
	Check(dlg, IDC_FKN_ROLLBACK, fkNetRollback != 0);
	Check(dlg, IDC_FKN_ROM, fkNetRomTransfer != 0);
	Check(dlg, IDC_FKN_STATE, fkNetStateTransfer != 0);
	Check(dlg, IDC_FKN_START_STATE, fkNetStartState != 0);
	Check(dlg, IDC_FKN_SPECTATORS, fkNetSpectators != 0);
	Check(dlg, IDC_FKN_SAME_DELAY, fkNetSameDelay != 0);
	SetStatus(FK_NetActive() ? FK_NetStatusText() :
		EncryptionAvailable() ? "Host a game or join one by address." : "Host a game or join one by address (no TLS in this build).");
}

// Reads the dialog into the options and fceux.cfg values.
static FK_NetOptions ReadOptions(HWND dlg)
{
	FK_NetOptions o;
	o.host = Checked(dlg, IDC_FKN_HOST);
	o.nick = GetText(dlg, IDC_FKN_NICK);
	o.transport = Item(dlg, IDC_FKN_PROTOCOL, CB_GETCURSEL, 0, 0) == 1 ? Transport::Udp : Transport::Tcp;
	BOOL parsed = FALSE;
	const UINT port = GetDlgItemInt(dlg, IDC_FKN_PORT, &parsed, FALSE);
	o.port = parsed ? (int)port : -1;
	o.inputDelay = ChosenDelay(dlg);
	o.allowRomTransfer = Checked(dlg, IDC_FKN_ROM);
	o.allowStateTransfer = Checked(dlg, IDC_FKN_STATE);
	o.encryption = EncryptionFromConfig();
	o.maxPlayers = MaxPlayers(dlg);
	o.sameDelay = Checked(dlg, IDC_FKN_SAME_DELAY);
	o.allowSpectators = Checked(dlg, IDC_FKN_SPECTATORS);
	o.allowLateJoin = Checked(dlg, IDC_FKN_LATE_JOIN);
	o.startFromState = Checked(dlg, IDC_FKN_START_STATE) && o.allowStateTransfer;
	o.rollback = Checked(dlg, IDC_FKN_ROLLBACK);
	o.listGame = fkNetListGame != 0;
	o.directory = Cfg(fkNetDirectory);
	o.directoryTls = fkNetDirectoryTls != 0;
	o.address = GetText(dlg, IDC_FKN_ADDRESS);
	while (!o.address.empty() && o.address[o.address.size() - 1] == ' ')
		o.address.erase(o.address.size() - 1);
	while (!o.address.empty() && o.address[0] == ' ')
		o.address.erase(0, 1);
	o.spectate = Checked(dlg, IDC_FKN_SPECTATE);
	if (!o.host && o.address == listedAddress && listedTransport == (int)o.transport)
		o.expectedFingerprint = listedFingerprint;

	fkNetHost = o.host;
	fkNetUdp = o.transport == Transport::Udp;
	if (parsed)
		fkNetPort = (int)port;
	if (o.host)
		fkNetHostDelay = o.inputDelay;
	else
		fkNetGuestDelay = o.inputDelay;
	fkNetRomTransfer = o.allowRomTransfer;
	fkNetStateTransfer = o.allowStateTransfer;
	fkNetMaxPlayers = o.maxPlayers;
	fkNetSameDelay = o.sameDelay;
	fkNetSpectators = o.allowSpectators;
	fkNetLateJoin = o.allowLateJoin;
	fkNetStartState = Checked(dlg, IDC_FKN_START_STATE);
	fkNetRollback = o.rollback;
	fkNetSpectate = o.spectate;
	SetCfg(fkNetAddress, o.address);
	if (!o.nick.empty())
	{
		SetCfg(fkNetNick, o.nick);
		FK_SetNetplayNickname(o.nick.c_str());
	}
	return o;
}

static void UpdateNetwin(void)
{
	HWND dlg = netwin;
	if (!dlg)
		return;
	const bool active = FK_NetActive();
	const bool idle = !active;
	const LobbyInfo lobby = FK_NetLobby();
	const bool host = idle ? Checked(dlg, IDC_FKN_HOST) : lobby.host;
	const bool running = FK_NetInGame();
	const bool starting = active && (lobby.starting || lobby.phase == Phase::Starting || running);

	Enable(dlg, IDC_FKN_HOST, idle);
	Enable(dlg, IDC_FKN_JOIN, idle);
	Enable(dlg, IDC_FKN_PORT, idle && host);
	Enable(dlg, IDC_FKN_PROTOCOL, idle);
	Enable(dlg, IDC_FKN_MAX_PLAYERS, idle && host);
	Enable(dlg, IDC_FKN_ADDRESS, idle && !host);
	Enable(dlg, IDC_FKN_NICK, idle);
	Enable(dlg, IDC_FKN_ROM, idle);
	Enable(dlg, IDC_FKN_STATE, idle);
	Enable(dlg, IDC_FKN_START_STATE, idle && host && Checked(dlg, IDC_FKN_STATE));
	Enable(dlg, IDC_FKN_SPECTATORS, idle && host);
	Enable(dlg, IDC_FKN_SPECTATE, idle && !host);
	Enable(dlg, IDC_FKN_LATE_JOIN, idle && host);
	Enable(dlg, IDC_FKN_ROLLBACK, idle && host);

	const int maxPlayers = idle ? MaxPlayers(dlg) : lobby.maxPlayers;
	const bool canSeparate = maxPlayers > 2 && (idle || lobby.players > 2 || lobby.phase == Phase::Lobby);
	const bool separate = idle ? (canSeparate && !Checked(dlg, IDC_FKN_SAME_DELAY)) : lobby.separateDelay;
	if (!idle)
		Check(dlg, IDC_FKN_SAME_DELAY, !separate);
	Enable(dlg, IDC_FKN_SAME_DELAY, host && maxPlayers > 2 && !starting);
	const bool guestMayChoose = idle || (lobby.selfSlot > 0 && lobby.selfSlot < kMaxPlayers && separate && !starting);
	Enable(dlg, IDC_FKN_DELAY, host ? !starting : guestMayChoose);
	SetText(dlg, IDC_FKN_DELAY_LABEL, host && !separate ? "Shared delay" : "Your delay");

	for (int p = 0; p < kMaxPlayers; p++)
	{
		const PlayerInfo &pi = lobby.slots[p];
		std::string name;
		char tag[8];
		sprintf(tag, "P%d", p + 1);
		name = tag;
		if (p == 0)
			name += " (host)";
		if (active && pi.present && !pi.nick.empty())
			name = std::string(tag) + " " + pi.nick;
		SetText(dlg, IDC_FKN_NAME1 + p, name);
		char text[64] = "--";
		if (active && pi.present)
		{
			if (p == lobby.selfSlot && lobby.host)
				strcpy(text, pi.delayChoice < 0 ? "host, Auto" : "host");
			else if (pi.pingMs >= 0)
				sprintf(text, "%d ms", pi.pingMs);
			else
				strcpy(text, "...");
			if (running && pi.delay >= 0)
				sprintf(text + strlen(text), ", %d fr", pi.delay);
			if (pi.needsRom)
				strcat(text, ", ROM");
		}
		SetText(dlg, IDC_FKN_PING1 + p, text);
	}

	if (idle)
		SetText(dlg, IDC_FKN_CONNECT, "Connect");
	else if (lobby.host)
		SetText(dlg, IDC_FKN_CONNECT, "Start game");
	else
		SetText(dlg, IDC_FKN_CONNECT, "Connect");
	Enable(dlg, IDC_FKN_CONNECT, idle || (lobby.host && !starting && lobby.canStart));
	SetText(dlg, IDC_FKN_CANCEL, idle ? "Close" : "Disconnect");
	const bool canChat = active && lobby.selfSlot >= 0 && lobby.selfSlot < kMaxPlayers;
	Enable(dlg, IDC_FKN_CHAT_INPUT, canChat);
	Enable(dlg, IDC_FKN_CHAT_SEND, canChat);
	if (active)
		SetStatus(FK_NetStatusText());
}

static void Connect(HWND dlg)
{
	if (FK_NetActive())
	{
		if (FK_NetIsHost())
		{
			std::string error;
			if (!FK_NetStartGame(error))
				SetStatus(error);
			UpdateNetwin();
		}
		return;
	}
	const FK_NetOptions options = ReadOptions(dlg);
	if (options.host && !GameInfo)
	{
		SetStatus("Open the game to host first (File > Open ROM).");
		return;
	}
	std::string error;
	if (!FK_NetBegin(options, error))
	{
		SetStatus(error);
		return;
	}
	SetText(dlg, IDC_FKN_CHAT_LOG, "");
	AppendChat(options.host ? "* Hosting." : "* Joining " + options.address + ".");
	SetTimer(dlg, kTimer, 250, NULL);
	UpdateNetwin();
}

static void SendChatLine(HWND dlg)
{
	const std::string text = GetText(dlg, IDC_FKN_CHAT_INPUT);
	if (text.find_first_not_of(' ') == std::string::npos)
		return;
	FK_NetSendChat(text);
	SetText(dlg, IDC_FKN_CHAT_INPUT, "");
}

static void ShowChild(HWND &win, int id, DLGPROC proc);
static INT_PTR CALLBACK SecurityProc(HWND, UINT, WPARAM, LPARAM);
static INT_PTR CALLBACK AdvancedProc(HWND, UINT, WPARAM, LPARAM);
static INT_PTR CALLBACK DirectoryProc(HWND, UINT, WPARAM, LPARAM);

static INT_PTR CALLBACK NetProc(HWND dlg, UINT msg, WPARAM wParam, LPARAM)
{
	switch (msg)
	{
	case WM_INITDIALOG:
		InitNetwin(dlg);
		netwin = dlg;
		UpdateNetwin();
		SetTimer(dlg, kTimer, 250, NULL);
		return TRUE;
	case WM_TIMER:
		if (wParam == kTimer)
		{
			UpdateNetwin();
			UpdateSecurity();
			return TRUE;
		}
		break;
	case WM_CLOSE:
		ShowWindow(dlg, SW_HIDE);   // the session continues; Disconnect ends it
		return TRUE;
	case WM_DESTROY:
		KillTimer(dlg, kTimer);
		netwin = 0;
		break;
	case WM_COMMAND:
	{
		const int id = LOWORD(wParam);
		const int code = HIWORD(wParam);
		switch (id)
		{
		case IDC_FKN_CONNECT:
		case IDOK:
			if (GetFocus() == GetDlgItem(dlg, IDC_FKN_CHAT_INPUT))
				SendChatLine(dlg);
			else
				Connect(dlg);
			return TRUE;
		case IDC_FKN_CHAT_SEND:
			SendChatLine(dlg);
			return TRUE;
		case IDCANCEL:
			ShowWindow(dlg, SW_HIDE);
			return TRUE;
		case IDC_FKN_CANCEL:
			if (FK_NetActive())
			{
				if (FK_NetInGame() && MessageBoxW(dlg, L"Leave the online game?", L"Network Play", MB_YESNO | MB_ICONQUESTION) != IDYES)
					return TRUE;
				FK_NetEnd("You left the session.");
			}
			else
				ShowWindow(dlg, SW_HIDE);
			UpdateNetwin();
			return TRUE;
		case IDC_FKN_OPEN_SECURITY:
			ShowChild(securityWin, IDD_FKN_SECURITY, SecurityProc);
			return TRUE;
		case IDC_FKN_OPEN_DIRECTORY:
			ShowChild(directoryWin, IDD_FKN_DIRECTORY, DirectoryProc);
			return TRUE;
		case IDC_FKN_HOST:
		case IDC_FKN_JOIN:
			if (!FK_NetActive())
				ShowDelay(dlg, Checked(dlg, IDC_FKN_HOST) ? fkNetHostDelay : fkNetGuestDelay);
			UpdateNetwin();
			return TRUE;
		case IDC_FKN_SAME_DELAY:
			fkNetSameDelay = Checked(dlg, IDC_FKN_SAME_DELAY);
			if (FK_NetActive() && FK_NetIsHost() && FK_NetSession())
				FK_NetSession()->SetSeparateDelay(!fkNetSameDelay);
			UpdateNetwin();
			return TRUE;
		case IDC_FKN_DELAY:
			if (code == CBN_SELCHANGE)
			{
				const int delay = ChosenDelay(dlg);
				if (Checked(dlg, IDC_FKN_HOST))
					fkNetHostDelay = delay;
				else
					fkNetGuestDelay = delay;
				if (FK_NetActive() && FK_NetSession())
					FK_NetSession()->SetInputDelay(delay);
			}
			return TRUE;
		case IDC_FKN_STATE:
		case IDC_FKN_MAX_PLAYERS:
			UpdateNetwin();
			return TRUE;
		}
		break;
	}
	}
	return FALSE;
}

void ShowNetplayConsole(void)
{
	InitGlue();
	if (!netwin)
		CreateDialog(fceu_hInstance, "NETMOO", hAppWnd, NetProc);
	if (netwin)
	{
		ShowWindow(netwin, SW_SHOW);
		SetForegroundWindow(netwin);
		UpdateNetwin();
	}
}

// ---- child windows -----------------------------------------------------------------------------------
static void ShowChild(HWND &win, int id, DLGPROC proc)
{
	InitGlue();
	if (!win)
		win = CreateDialog(fceu_hInstance, MAKEINTRESOURCE(id), hAppWnd, proc);
	if (win)
	{
		ShowWindow(win, SW_SHOW);
		SetForegroundWindow(win);
	}
}

// Netplay Encryption.
static void UpdateSecurity(void)
{
	HWND dlg = securityWin;
	if (!dlg || !IsWindowVisible(dlg))
		return;
	const bool idle = !FK_NetActive();
	const bool tls = EncryptionAvailable();
	Enable(dlg, IDC_FKN_ENCRYPTION, idle && tls);
	Enable(dlg, IDC_FKN_FORCE, idle && tls);
	const LobbyInfo lobby = FK_NetLobby();
	if (!idle)
	{
		Item(dlg, IDC_FKN_ENCRYPTION, CB_SETCURSEL, (WPARAM)lobby.encryption, 0);
		std::string fp = lobby.hostFingerprint;
		if (fp.empty())
			fp = lobby.pendingFingerprint;
		SetText(dlg, IDC_FKN_FINGERPRINT, fp);
		std::string info;
		for (size_t i = 0; i < lobby.connections.size(); i++)
		{
			const PeerSecurity &c = lobby.connections[i];
			if (!info.empty())
				info += "\r\n";
			info += c.label + "  " + c.transport + "  " + c.security;
		}
		SetText(dlg, IDC_FKN_CONNECTIONS, info.empty() ? "No peers connected." : info);
		std::string note = std::string("Level now: ") + EncryptionName(lobby.encryption) +
			(lobby.encryptionReady ? " (locked)" : "") + (lobby.forcedByPeer ? ", forced by a peer" : "") +
			(lobby.customCertificateFailed ? ", generated certificate (the custom one failed)" : "");
		SetText(dlg, IDC_FKN_SECURITY_NOTE, note);
	}
	else
	{
		SetText(dlg, IDC_FKN_FINGERPRINT, listedFingerprint);
		SetText(dlg, IDC_FKN_CONNECTIONS, "Not connected.");
		SetText(dlg, IDC_FKN_SECURITY_NOTE, tls ? (fkNetForceEncryption ?
			"Force Encryption: peers that disagree with this level are refused." :
			"The host's level applies unless a peer forces encryption.") : "This build has no TLS support.");
	}
}

static INT_PTR CALLBACK SecurityProc(HWND dlg, UINT msg, WPARAM wParam, LPARAM)
{
	switch (msg)
	{
	case WM_INITDIALOG:
		for (int i = 0; i <= 2; i++)
			Item(dlg, IDC_FKN_ENCRYPTION, CB_ADDSTRING, 0, (LPARAM)EncryptionName((Encryption)i));
		Item(dlg, IDC_FKN_ENCRYPTION, CB_SETCURSEL, Clamp(fkNetEncryption, 0, 2), 0);
		Check(dlg, IDC_FKN_FORCE, fkNetForceEncryption != 0);
		securityWin = dlg;
		UpdateSecurity();
		return TRUE;
	case WM_SHOWWINDOW:
		if (wParam)
			PostMessage(dlg, WM_APP, 0, 0);
		break;
	case WM_APP:
		UpdateSecurity();
		return TRUE;
	case WM_CLOSE:
		ShowWindow(dlg, SW_HIDE);
		return TRUE;
	case WM_DESTROY:
		securityWin = 0;
		break;
	case WM_COMMAND:
		switch (LOWORD(wParam))
		{
		case IDCANCEL:
		case IDOK:
			ShowWindow(dlg, SW_HIDE);
			return TRUE;
		case IDC_FKN_ENCRYPTION:
			if (HIWORD(wParam) == CBN_SELCHANGE && !FK_NetActive())
				fkNetEncryption = Clamp((int)Item(dlg, IDC_FKN_ENCRYPTION, CB_GETCURSEL, 0, 0), 0, 2);
			return TRUE;
		case IDC_FKN_FORCE:
			if (!FK_NetActive())
				fkNetForceEncryption = Checked(dlg, IDC_FKN_FORCE);
			UpdateSecurity();
			return TRUE;
		case IDC_FKN_OPEN_ADVANCED:
			ShowChild(advancedWin, IDD_FKN_ADVANCED, AdvancedProc);
			return TRUE;
		}
		break;
	}
	return FALSE;
}

// Advanced Encryption.
static const char *kChoiceNames[] = { "Allow", "Prefer", "Disallow" };

static void UpdateAdvanced(void)
{
	HWND dlg = advancedWin;
	if (!dlg)
		return;
	const bool edit = !FK_NetActive() && EncryptionAvailable();
	for (int i = 0; i < kCipherCount; i++)
		Enable(dlg, IDC_FKN_CIPHER0 + i, edit);
	for (int i = 0; i < kGroupCount; i++)
		Enable(dlg, IDC_FKN_GROUP0 + i, edit);
	Enable(dlg, IDC_FKN_CERTIFICATE, edit);
	Enable(dlg, IDC_FKN_CERT_FALLBACK, edit);
	bool cipher = false, group = false;
	for (int i = 0; i < kCipherCount; i++)
		cipher |= ChoiceAt(fkNetCiphers, i) != Choice::Disallow;
	for (int i = 0; i < kGroupCount; i++)
		group |= ChoiceAt(fkNetGroups, i) != Choice::Disallow;
	SetText(dlg, IDC_FKN_ALGO_STATUS, !cipher ? "Allow at least one cipher suite." :
		!group ? "Allow at least one key exchange group." : "");
	SetText(dlg, IDC_FKN_CERT_STATUS, fkNetCertificate && *fkNetCertificate ?
		"Custom certificate: " + CertificatePath(fkNetCertificate) :
		std::string("A certificate is generated for each hosted game; guests trust it on first use."));
}

static void ChooseCertificate(HWND dlg)
{
	HMENU menu = CreatePopupMenu();
	if (!menu)
		return;
	AppendMenuA(menu, MF_STRING, 1, "Choose certificate and key...");
	AppendMenuA(menu, MF_STRING | (fkNetCertificate && *fkNetCertificate ? 0 : MF_CHECKED), 2, "Use generated certificate");
	RECT r;
	GetWindowRect(GetDlgItem(dlg, IDC_FKN_CERTIFICATE), &r);
	const int choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, r.left, r.bottom, 0, dlg, NULL);
	DestroyMenu(menu);
	if (choice == 1)
	{
		// UTF-8 in fceux.cfg; the TLS code opens the files with wide paths.
		WCHAR cert[MAX_PATH] = L"", key[MAX_PATH] = L"";
		lstrcpynW(cert, Wide(CertificatePath(fkNetCertificate)).c_str(), MAX_PATH);
		OPENFILENAMEW ofn;
		memset(&ofn, 0, sizeof(ofn));
		ofn.lStructSize = sizeof(ofn);
		ofn.hwndOwner = dlg;
		ofn.lpstrFilter = L"PEM files\0*.pem;*.crt;*.key\0All files\0*.*\0";
		ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
		ofn.lpstrTitle = L"Choose the certificate or full chain in PEM format";
		ofn.lpstrFile = cert;
		ofn.nMaxFile = MAX_PATH;
		if (!GetOpenFileNameW(&ofn))
			return;
		const std::string keyPath = CertificatePath(fkNetPrivateKey);
		lstrcpynW(key, keyPath.empty() ? cert : Wide(keyPath).c_str(), MAX_PATH);
		ofn.lpstrTitle = L"Choose the private key, or the same PEM file if it contains both";
		ofn.lpstrFile = key;
		if (!GetOpenFileNameW(&ofn))
			return;
		SetCfg(fkNetCertificate, Narrow(cert));
		SetCfg(fkNetPrivateKey, Narrow(key));
	}
	else if (choice == 2)
	{
		SetCfg(fkNetCertificate, "");
		SetCfg(fkNetPrivateKey, "");
	}
	UpdateAdvanced();
}

static INT_PTR CALLBACK AdvancedProc(HWND dlg, UINT msg, WPARAM wParam, LPARAM lParam)
{
	switch (msg)
	{
	case WM_INITDIALOG:
		for (int i = 0; i < kCipherCount; i++)
		{
			SetText(dlg, IDC_FKN_CIPHER_NAME0 + i, CipherName(i));
			for (int c = 0; c < 3; c++)
				Item(dlg, IDC_FKN_CIPHER0 + i, CB_ADDSTRING, 0, (LPARAM)kChoiceNames[c]);
			Item(dlg, IDC_FKN_CIPHER0 + i, CB_SETCURSEL, (WPARAM)ChoiceAt(fkNetCiphers, i), 0);
		}
		for (int i = 0; i < kGroupCount; i++)
		{
			SetText(dlg, IDC_FKN_GROUP_NAME0 + i, GroupName(i));
			for (int c = 0; c < 3; c++)
				Item(dlg, IDC_FKN_GROUP0 + i, CB_ADDSTRING, 0, (LPARAM)kChoiceNames[c]);
			Item(dlg, IDC_FKN_GROUP0 + i, CB_SETCURSEL, (WPARAM)ChoiceAt(fkNetGroups, i), 0);
		}
		Check(dlg, IDC_FKN_CERT_FALLBACK, fkNetCertFallback != 0);
		advancedWin = dlg;
		UpdateAdvanced();
		return TRUE;
	case WM_CTLCOLORSTATIC:
	{
		const int id = GetDlgCtrlID((HWND)lParam);
		if (id >= IDC_FKN_GROUP_NAME0 && id < IDC_FKN_GROUP_NAME0 + 3)
		{
			// Hybrid ML-KEM groups (post-quantum), as in VirtuaNES-K.
			HDC dc = (HDC)wParam;
			const COLORREF bg = GetSysColor(COLOR_3DFACE);
			const bool dark = GetRValue(bg) + GetGValue(bg) + GetBValue(bg) < 384;
			SetTextColor(dc, dark ? RGB(128, 234, 163) : RGB(0, 105, 52));
			SetBkColor(dc, bg);
			return (INT_PTR)GetSysColorBrush(COLOR_3DFACE);
		}
		break;
	}
	case WM_CLOSE:
		ShowWindow(dlg, SW_HIDE);
		return TRUE;
	case WM_DESTROY:
		advancedWin = 0;
		break;
	case WM_COMMAND:
	{
		const int id = LOWORD(wParam);
		if (HIWORD(wParam) == CBN_SELCHANGE && !FK_NetActive())
		{
			const int sel = (int)Item(dlg, id, CB_GETCURSEL, 0, 0);
			if (id >= IDC_FKN_CIPHER0 && id < IDC_FKN_CIPHER0 + kCipherCount)
				SetChoiceAt(fkNetCiphers, id - IDC_FKN_CIPHER0, sel);
			else if (id >= IDC_FKN_GROUP0 && id < IDC_FKN_GROUP0 + kGroupCount)
				SetChoiceAt(fkNetGroups, id - IDC_FKN_GROUP0, sel);
			UpdateAdvanced();
			return TRUE;
		}
		switch (id)
		{
		case IDCANCEL:
		case IDOK:
			ShowWindow(dlg, SW_HIDE);
			return TRUE;
		case IDC_FKN_CERTIFICATE:
			ChooseCertificate(dlg);
			return TRUE;
		case IDC_FKN_CERT_FALLBACK:
			fkNetCertFallback = Checked(dlg, IDC_FKN_CERT_FALLBACK);
			return TRUE;
		}
		break;
	}
	}
	return FALSE;
}

// Waiting Games.
static void UpdateDirectory(void)
{
	HWND dlg = directoryWin;
	if (!dlg)
		return;
	const bool idle = !FK_NetActive();
	Enable(dlg, IDC_FKN_REFRESH, !listing);
	Enable(dlg, IDC_FKN_LIST_GAME, idle);
	Enable(dlg, IDC_FKN_DIRECTORY, idle && !listing);
	Enable(dlg, IDC_FKN_DIRECTORY_TLS, idle && !listing && EncryptionAvailable());
	Enable(dlg, IDC_FKN_JOIN_LISTED, idle && Item(dlg, IDC_FKN_GAMES, LB_GETCURSEL, 0, 0) != LB_ERR);
	if (!idle && FK_NetIsHost())
	{
		const LobbyInfo lobby = FK_NetLobby();
		if (!lobby.directoryStatus.empty())
			SetText(dlg, IDC_FKN_DIRECTORY_STATUS, "Your game: " + lobby.directoryStatus);
	}
}

static void ReadDirectoryFields(HWND dlg)
{
	std::string dir = GetText(dlg, IDC_FKN_DIRECTORY);
	while (!dir.empty() && dir[dir.size() - 1] == ' ')
		dir.erase(dir.size() - 1);
	SetCfg(fkNetDirectory, dir);
	fkNetDirectoryTls = Checked(dlg, IDC_FKN_DIRECTORY_TLS);
	fkNetListGame = Checked(dlg, IDC_FKN_LIST_GAME);
}

static void Refresh(HWND dlg)
{
	if (listing)
		return;
	ReadDirectoryFields(dlg);
	const std::string dir = Cfg(fkNetDirectory);
	if (dir.empty())
	{
		SetText(dlg, IDC_FKN_DIRECTORY_STATUS, "Enter the waiting-games directory address.");
		return;
	}
	if (listThread.joinable())
		listThread.join();
	listing = true;
	SetText(dlg, IDC_FKN_DIRECTORY_STATUS, "Reading the waiting games...");
	const bool tls = fkNetDirectoryTls != 0;
	HWND target = dlg;
	try
	{
		listThread = std::thread([dir, tls, target]() {
			Listed *result = new Listed();
			result->ok = ListGames(dir, tls, result->games, result->error);
			if (!PostMessage(target, kListDone, 0, (LPARAM)result))
				delete result;
		});
	}
	catch (...)
	{
		listing = false;
		SetText(dlg, IDC_FKN_DIRECTORY_STATUS, "Could not start the directory request.");
	}
	UpdateDirectory();
}

static void ShowListed(HWND dlg, Listed *result)
{
	listing = false;
	if (listThread.joinable())
		listThread.join();
	Item(dlg, IDC_FKN_GAMES, LB_RESETCONTENT, 0, 0);
	listedGames.clear();
	if (!result->ok)
	{
		SetText(dlg, IDC_FKN_DIRECTORY_STATUS, result->error.empty() ? "Could not read the waiting-game directory." : result->error);
		UpdateDirectory();
		return;
	}
	listedGames = result->games;
	for (size_t i = 0; i < listedGames.size(); i++)
	{
		const ListedGame &gm = listedGames[i];
		char counts[32] = "";
		if (gm.maxPlayers)
			sprintf(counts, " (%d/%d)", gm.players, gm.maxPlayers);
		std::string row = (gm.title.empty() ? std::string("(untitled)") : gm.title) + " - " + gm.nick + counts + "  " +
			(gm.transport == Transport::Udp ? "UDP" : "TCP") + "  " + EncryptionName(gm.encryption) +
			(gm.forced ? " (forced)" : "") + "  " + gm.address;
		SendDlgItemMessageW(dlg, IDC_FKN_GAMES, LB_ADDSTRING, 0, (LPARAM)Wide(row).c_str());
	}
	SetText(dlg, IDC_FKN_DIRECTORY_STATUS, listedGames.empty() ? "No games are waiting." : "Select a game to join.");
	UpdateDirectory();
}

static void SelectListed(HWND dlg, bool join)
{
	const LRESULT row = Item(dlg, IDC_FKN_GAMES, LB_GETCURSEL, 0, 0);
	if (row < 0 || (size_t)row >= listedGames.size())
		return;
	const ListedGame &gm = listedGames[row];
	listedAddress = gm.address;
	listedFingerprint = gm.fingerprint;
	listedTransport = (int)gm.transport;
	UpdateDirectory();
	if (!join || FK_NetActive())
		return;
	ShowNetplayConsole();
	if (!netwin)
		return;
	CheckRadioButton(netwin, IDC_FKN_HOST, IDC_FKN_JOIN, IDC_FKN_JOIN);
	SetText(netwin, IDC_FKN_ADDRESS, gm.address);
	Item(netwin, IDC_FKN_PROTOCOL, CB_SETCURSEL, gm.transport == Transport::Udp ? 1 : 0, 0);
	ShowDelay(netwin, fkNetGuestDelay);
	Connect(netwin);
}

static INT_PTR CALLBACK DirectoryProc(HWND dlg, UINT msg, WPARAM wParam, LPARAM lParam)
{
	switch (msg)
	{
	case WM_INITDIALOG:
		Item(dlg, IDC_FKN_DIRECTORY, EM_SETLIMITTEXT, 127, 0);
		SetText(dlg, IDC_FKN_DIRECTORY, Cfg(fkNetDirectory));
		Check(dlg, IDC_FKN_DIRECTORY_TLS, fkNetDirectoryTls != 0 && EncryptionAvailable());
		Check(dlg, IDC_FKN_LIST_GAME, fkNetListGame != 0);
		Item(dlg, IDC_FKN_GAMES, LB_SETHORIZONTALEXTENT, 1200, 0);
		directoryWin = dlg;
		UpdateDirectory();
		return TRUE;
	case WM_CLOSE:
		ShowWindow(dlg, SW_HIDE);
		return TRUE;
	case WM_DESTROY:
		directoryWin = 0;
		break;
	default:
		if (msg == kListDone)
		{
			Listed *result = (Listed *)lParam;
			ShowListed(dlg, result);
			delete result;
			return TRUE;
		}
		break;
	case WM_COMMAND:
		switch (LOWORD(wParam))
		{
		case IDCANCEL:
		case IDOK:
			ReadDirectoryFields(dlg);
			ShowWindow(dlg, SW_HIDE);
			return TRUE;
		case IDC_FKN_REFRESH:
			Refresh(dlg);
			return TRUE;
		case IDC_FKN_DIRECTORY_TLS:
		case IDC_FKN_LIST_GAME:
			if (!FK_NetActive())
				ReadDirectoryFields(dlg);
			return TRUE;
		case IDC_FKN_DIRECTORY:
			if (HIWORD(wParam) == EN_KILLFOCUS && !FK_NetActive())
				ReadDirectoryFields(dlg);
			return TRUE;
		case IDC_FKN_GAMES:
			if (HIWORD(wParam) == LBN_SELCHANGE)
				SelectListed(dlg, false);
			else if (HIWORD(wParam) == LBN_DBLCLK)
				SelectListed(dlg, true);
			return TRUE;
		case IDC_FKN_JOIN_LISTED:
			SelectListed(dlg, true);
			return TRUE;
		}
		break;
	}
	return FALSE;
}

// ---- main window and main loop --------------------------------------------------------------------------
bool FK_NetWinIsLink(const char *text)
{
	return IsJoinLink(text);
}

void FK_NetWinOpenLink(const char *link)
{
	std::string address, error;
	Transport transport;
	if (!ParseJoinLink(link ? link : "", address, transport, error))
	{
		MessageBoxW(hAppWnd, Wide(error).c_str(), L"Network Play", MB_OK | MB_ICONWARNING);
		return;
	}
	ShowNetplayConsole();
	if (!netwin)
		return;
	if (FK_NetActive())
	{
		SetStatus("Leave the current session before joining " + address + ".");
		return;
	}
	CheckRadioButton(netwin, IDC_FKN_HOST, IDC_FKN_JOIN, IDC_FKN_JOIN);
	SetText(netwin, IDC_FKN_ADDRESS, address);
	Item(netwin, IDC_FKN_PROTOCOL, CB_SETCURSEL, transport == Transport::Udp ? 1 : 0, 0);
	ShowDelay(netwin, fkNetGuestDelay);
	UpdateNetwin();
	SetStatus("Press Connect to join " + address + (transport == Transport::Udp ? " (UDP)." : " (TCP)."));
}

bool FK_NetWinDialogMessage(MSG *msg)
{
	HWND wins[4] = { netwin, securityWin, advancedWin, directoryWin };
	for (int i = 0; i < 4; i++)
	{
		if (wins[i] && (msg->hwnd == wins[i] || IsChild(wins[i], msg->hwnd)) && IsDialogMessage(wins[i], msg))
			return true;
	}
	return false;
}

void FK_NetWinPoll(void)
{
	InitGlue();
	FK_NetPoll();
}

void FK_NetWinStalled(void)
{
	FCEUD_UpdateInput();
	_updateWindow();
}

bool FK_NetWinCommand(HWND, WORD id)
{
	switch (id)
	{
	case ID_FK_NETPLAY:
		ShowNetplayConsole();
		return true;
	case ID_FK_ENCRYPTION:
		ShowChild(securityWin, IDD_FKN_SECURITY, SecurityProc);
		UpdateSecurity();
		return true;
	case ID_FK_WAITING_GAMES:
		ShowChild(directoryWin, IDD_FKN_DIRECTORY, DirectoryProc);
		return true;
	case ID_FK_DISCONNECT:
		// TODO(orchestrator): Kaillera's FK_KailleraWinCommand takes ID_FK_DISCONNECT first while a
		// Kaillera game runs; this handler only claims it for native netplay, so the order does not matter.
		if (!FK_NetActive())
			return false;
		FK_NetEnd("You left the session.");
		return true;
	default:
		return false;
	}
}
