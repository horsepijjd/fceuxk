// FCEUXK Win32 Chat window (see fk_chatui.h).
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING); GPL-3.0-or-later when
// linked with wolfSSL. Modeled on VirtuaNES-K's netplay chat window (ChatDlg.cpp) by the same author.

#include "common.h"
#include "fk_chatui.h"
#include "fk_chatui_res.h"
#include "../../fceuxk/chat.h"
#include "../../fceuxk/netglue.h"

#include <string>
#include <vector>

static HWND chatWin = 0;
static uint64_t shownSeq = 0;          // newest transcript line in the window
static bool sessionWasActive = false;  // native netplay, for the automatic opening
static DWORD lastStateUpdate = 0;

// Control positions from the dialog template, for resizing: distances to the client edges.
static RECT templateClient, templateLog, templateInput, templateSend;
static POINT minTrack;

static std::wstring Wide(const std::string &utf8)
{
	const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, NULL, 0);
	std::wstring w(n > 0 ? n : 1, L'\0');
	if (n > 0)
		MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, &w[0], n);
	w.resize(wcslen(w.c_str()));
	return w;
}

static std::string Narrow(const std::wstring &w)
{
	const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, NULL, 0, NULL, NULL);
	std::string s(n > 0 ? n : 1, '\0');
	if (n > 0)
		WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, NULL, NULL);
	s.resize(strlen(s.c_str()));
	return s;
}

static std::wstring LineText(const FK_ChatHistoryLine &line)
{
	if (line.kind == FK_CHAT_LINE_SYSTEM)
		return L"* " + Wide(line.text);
	return Wide(line.text);
}

// Appends the transcript lines the window does not show yet.
static void AppendNewLines(void)
{
	if (!chatWin || FK_ChatHistoryChangeCount() == shownSeq)
		return;
	std::vector<FK_ChatHistoryLine> lines;
	FK_ChatHistoryRead(shownSeq, lines);
	if (lines.empty())
		return;
	shownSeq = lines.back().seq;
	HWND log = GetDlgItem(chatWin, IDC_FK_CHAT_LOG);
	int len = GetWindowTextLengthW(log);
	std::wstring text;
	for (size_t i = 0; i < lines.size(); i++)
	{
		if (len || !text.empty())
			text += L"\r\n";
		text += LineText(lines[i]);
	}
	if (len + (int)text.size() > 60000)
	{
		// Keep the newest part: remove whole lines from the start.
		std::wstring all(len + 1, L'\0');
		GetWindowTextW(log, &all[0], len + 1);
		all.resize(wcslen(all.c_str()));
		all += text;
		size_t cut = all.size() - 40000;
		const size_t eol = all.find(L"\r\n", cut);
		cut = eol == std::wstring::npos ? cut : eol + 2;
		SetWindowTextW(log, all.c_str() + cut);
	}
	else
	{
		SendMessageW(log, EM_SETSEL, len, len);
		SendMessageW(log, EM_REPLACESEL, FALSE, (LPARAM)text.c_str());
	}
	len = GetWindowTextLengthW(log);
	SendMessageW(log, EM_SETSEL, len, len);
	SendMessageW(log, EM_SCROLLCARET, 0, 0);
}

static void UpdateState(void)
{
	if (!chatWin)
		return;
	const bool canSend = FK_NetChatWindowCanSend();
	HWND items[2] = { GetDlgItem(chatWin, IDC_FK_CHAT_INPUT), GetDlgItem(chatWin, IDC_FK_CHAT_SEND) };
	for (int i = 0; i < 2; i++)
	{
		if (items[i] && (IsWindowEnabled(items[i]) != 0) != canSend)
			EnableWindow(items[i], canSend ? TRUE : FALSE);
	}
}

static void SendTyped(HWND dlg)
{
	HWND input = GetDlgItem(dlg, IDC_FK_CHAT_INPUT);
	const int len = GetWindowTextLengthW(input);
	std::wstring w(len + 1, L'\0');
	GetWindowTextW(input, &w[0], len + 1);
	w.resize(wcslen(w.c_str()));
	const std::string text = Narrow(w);
	if (text.find_first_not_of(' ') == std::string::npos)
		return;
	if (FK_NetChatWindowSend(text))
		SetWindowTextW(input, L"");
	AppendNewLines();
	UpdateState();
	SetFocus(input);
}

static RECT ChildRect(HWND dlg, int id)
{
	RECT r;
	GetWindowRect(GetDlgItem(dlg, id), &r);
	MapWindowPoints(NULL, dlg, (POINT *)&r, 2);
	return r;
}

// The log fills the window; the input line and Send stay at the bottom.
static void Layout(HWND dlg)
{
	RECT c;
	GetClientRect(dlg, &c);
	const int right = c.right - (templateClient.right - templateLog.right);
	const int bottomGap = templateClient.bottom - templateInput.bottom;
	const int inputH = templateInput.bottom - templateInput.top;
	const int sendW = templateSend.right - templateSend.left;
	const int sendH = templateSend.bottom - templateSend.top;
	const int inputTop = c.bottom - bottomGap - inputH;
	const int sendLeft = right - sendW;
	HDWP dwp = BeginDeferWindowPos(3);
	if (!dwp)
		return;
	dwp = DeferWindowPos(dwp, GetDlgItem(dlg, IDC_FK_CHAT_LOG), NULL, templateLog.left, templateLog.top,
		right - templateLog.left, inputTop - (templateInput.top - templateLog.bottom) - templateLog.top, SWP_NOZORDER);
	if (dwp)
		dwp = DeferWindowPos(dwp, GetDlgItem(dlg, IDC_FK_CHAT_INPUT), NULL, templateInput.left, inputTop,
			sendLeft - (templateSend.left - templateInput.right) - templateInput.left, inputH, SWP_NOZORDER);
	if (dwp)
		dwp = DeferWindowPos(dwp, GetDlgItem(dlg, IDC_FK_CHAT_SEND), NULL, sendLeft, inputTop + (inputH - sendH) / 2,
			sendW, sendH, SWP_NOZORDER);
	if (dwp)
		EndDeferWindowPos(dwp);
}

// Beside the main window (right, else left), inside the work area.
static void PlaceBesideMain(HWND dlg)
{
	RECT owner, own, work;
	if (!hAppWnd || !GetWindowRect(hAppWnd, &owner) || !GetWindowRect(dlg, &own))
		return;
	if (!SystemParametersInfo(SPI_GETWORKAREA, 0, &work, 0))
		return;
	const int w = own.right - own.left, h = own.bottom - own.top;
	int x = owner.right + 8;
	if (x + w > work.right)
		x = owner.left - w - 8;
	if (x < work.left)
		x = work.right - w;
	int y = owner.top;
	if (y + h > work.bottom)
		y = work.bottom - h;
	if (y < work.top)
		y = work.top;
	SetWindowPos(dlg, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static INT_PTR CALLBACK ChatProc(HWND dlg, UINT msg, WPARAM wParam, LPARAM lParam)
{
	switch (msg)
	{
	case WM_INITDIALOG:
	{
		chatWin = dlg;
		GetClientRect(dlg, &templateClient);
		templateLog = ChildRect(dlg, IDC_FK_CHAT_LOG);
		templateInput = ChildRect(dlg, IDC_FK_CHAT_INPUT);
		templateSend = ChildRect(dlg, IDC_FK_CHAT_SEND);
		RECT w;
		GetWindowRect(dlg, &w);
		minTrack.x = (w.right - w.left) * 2 / 3;
		minTrack.y = (w.bottom - w.top) / 2;
		SendDlgItemMessageW(dlg, IDC_FK_CHAT_LOG, EM_SETLIMITTEXT, 0, 0);
		SendDlgItemMessageW(dlg, IDC_FK_CHAT_INPUT, EM_SETLIMITTEXT, fceuxk::net::kChatLimit, 0);
		PlaceBesideMain(dlg);
		shownSeq = 0;
		AppendNewLines();
		UpdateState();
		return TRUE;
	}
	case WM_SIZE:
		if (wParam != SIZE_MINIMIZED && chatWin == dlg)   // not before WM_INITDIALOG
			Layout(dlg);
		return TRUE;
	case WM_GETMINMAXINFO:
		if (minTrack.x)
		{
			MINMAXINFO *mmi = (MINMAXINFO *)lParam;
			mmi->ptMinTrackSize = minTrack;
		}
		return TRUE;
	case WM_CTLCOLORSTATIC:
		// The read-only transcript keeps the window background of an edit control.
		if ((HWND)lParam == GetDlgItem(dlg, IDC_FK_CHAT_LOG))
		{
			SetTextColor((HDC)wParam, GetSysColor(COLOR_WINDOWTEXT));
			SetBkColor((HDC)wParam, GetSysColor(COLOR_WINDOW));
			return (INT_PTR)GetSysColorBrush(COLOR_WINDOW);
		}
		break;
	case WM_CLOSE:
		ShowWindow(dlg, SW_HIDE);
		return TRUE;
	case WM_DESTROY:
		chatWin = 0;
		break;
	case WM_COMMAND:
		switch (LOWORD(wParam))
		{
		case IDOK:   // Enter in the input line
		case IDC_FK_CHAT_SEND:
			SendTyped(dlg);
			return TRUE;
		case IDCANCEL:
			ShowWindow(dlg, SW_HIDE);
			if (hAppWnd)
				SetForegroundWindow(hAppWnd);
			return TRUE;
		}
		break;
	}
	return FALSE;
}

void FK_ChatWinShow(bool activate)
{
	if (!chatWin)
		CreateDialogParamW(fceu_hInstance, MAKEINTRESOURCEW(IDD_FK_CHAT_WINDOW), hAppWnd, ChatProc, 0);
	if (!chatWin)
		return;
	AppendNewLines();
	UpdateState();
	if (activate)
	{
		ShowWindow(chatWin, SW_SHOW);
		if (IsIconic(chatWin))
			ShowWindow(chatWin, SW_RESTORE);
		SetForegroundWindow(chatWin);
		HWND input = GetDlgItem(chatWin, IDC_FK_CHAT_INPUT);
		if (IsWindowEnabled(input))
			SetFocus(input);
	}
	else if (!IsWindowVisible(chatWin))
		ShowWindow(chatWin, SW_SHOWNOACTIVATE);
}

bool FK_ChatWinDialogMessage(MSG *msg)
{
	return chatWin && (msg->hwnd == chatWin || IsChild(chatWin, msg->hwnd)) && IsDialogMessageW(chatWin, msg);
}

void FK_ChatWinPoll(void)
{
	const bool active = FK_NetActive();
	if (active && !sessionWasActive && FK_ChatGetAutoOpenWindow())
		FK_ChatWinShow(false);
	sessionWasActive = active;
	if (!chatWin)
		return;
	AppendNewLines();
	const DWORD now = GetTickCount();
	if (now - lastStateUpdate >= 200)
	{
		lastStateUpdate = now;
		UpdateState();
	}
}

bool FK_ChatWinHasKeyboard(void)
{
	if (!chatWin)
		return false;
	const HWND fg = GetForegroundWindow();
	return fg && (fg == chatWin || IsChild(chatWin, fg));
}
