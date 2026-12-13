// FCEUXK Qt Chat window (see FkChatWindow.h).
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING); GPL-3.0-or-later when
// linked with wolfSSL. Modeled on VirtuaNES-K's netplay chat window (ChatDlg.cpp) by the same author.

// netglue.h first: Qt defines "slots" as a macro, and LobbyInfo has a member of that name.
#include "../../fceuxk/netglue.h"
#include "../../fceuxk/chat.h"

#include <QApplication>
#include <QCloseEvent>
#include <QDialog>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QScrollBar>
#include <QTimer>
#include <QVBoxLayout>

#include "Qt/FkChatWindow.h"
#include "Qt/FkNetplay.h"
#include "Qt/ConsoleWindow.h"
#include "Qt/fceuWrapper.h"

#include <atomic>
#include <chrono>
#include <string>
#include <vector>

#ifdef slots
#undef slots
#endif

namespace
{
std::atomic<bool> canSend(false);   // FK_NetChatWindowCanSend, from the emulator thread

QString Q(const std::string &s) { return QString::fromUtf8(s.data(), (int)s.size()); }

class ChatWindow : public QDialog
{
public:
	QPlainTextEdit *log;
	QLineEdit *input;
	QPushButton *send;
	uint64_t shown = 0;   // newest transcript line in the window

	explicit ChatWindow(QWidget *parent) : QDialog(parent)
	{
		setObjectName("fkChatWindow");
		setWindowTitle(tr("Chat"));
		setModal(false);
		setSizeGripEnabled(true);
		QVBoxLayout *layout = new QVBoxLayout(this);
		layout->setContentsMargins(6, 6, 6, 6);
		log = new QPlainTextEdit();
		log->setObjectName("fkChatLog");
		log->setReadOnly(true);
		log->setMaximumBlockCount(FK_CHAT_HISTORY_MAX);
		layout->addWidget(log, 1);
		QHBoxLayout *row = new QHBoxLayout();
		input = new QLineEdit();
		input->setObjectName("fkChatInput");
		input->setMaxLength(fceuxk::net::kChatLimit);
		send = new QPushButton(tr("Send"));
		send->setObjectName("fkChatSend");
		send->setAutoDefault(false);
		row->addWidget(input, 1);
		row->addWidget(send);
		layout->addLayout(row);
		resize(420, 300);
		setMinimumSize(260, 150);
		connect(send, &QPushButton::clicked, this, [this] { sendTyped(); });
		connect(input, &QLineEdit::returnPressed, this, [this] { sendTyped(); });
	}

	void refresh(void)
	{
		const bool enable = canSend.load();
		if (input->isEnabled() != enable)
			input->setEnabled(enable);
		if (send->isEnabled() != enable)
			send->setEnabled(enable);
		if (FK_ChatHistoryChangeCount() == shown)
			return;
		std::vector<FK_ChatHistoryLine> lines;
		FK_ChatHistoryRead(shown, lines);
		if (lines.empty())
			return;
		shown = lines.back().seq;
		QScrollBar *bar = log->verticalScrollBar();
		for (size_t i = 0; i < lines.size(); i++)
			log->appendPlainText((lines[i].kind == FK_CHAT_LINE_SYSTEM ? QString("* ") : QString()) + Q(lines[i].text));
		bar->setValue(bar->maximum());
	}

	void sendTyped(void)
	{
		const QString text = input->text();
		if (text.trimmed().isEmpty())
			return;
		bool sent;
		{
			FCEU_WRAPPER_SCOPED_LOCK();
			sent = FK_NetChatWindowSend(std::string(text.toUtf8().constData()));
			canSend = FK_NetChatWindowCanSend();
		}
		if (sent)
			input->clear();
		refresh();
		input->setFocus();
	}

	// Beside the main window (right, else left), on its screen.
	void placeBesideMain(void)
	{
		if (!consoleWindow)
			return;
		const QRect main = consoleWindow->frameGeometry();
		QScreen *screen = QGuiApplication::screenAt(main.center());
		const QRect area = screen ? screen->availableGeometry() : QRect();
		const QSize size = frameGeometry().size();
		int x = main.right() + 8;
		if (area.isValid() && x + size.width() > area.right())
			x = main.left() - size.width() - 8;
		if (area.isValid() && x < area.left())
			x = area.right() - size.width();
		int y = main.top();
		if (area.isValid() && y + size.height() > area.bottom())
			y = area.bottom() - size.height();
		if (area.isValid() && y < area.top())
			y = area.top();
		move(x, y);
	}

protected:
	void closeEvent(QCloseEvent *event) override
	{
		hide();
		event->ignore();
	}
	void reject() override { hide(); }
};

QPointer<ChatWindow> chatWindow;
QTimer *chatTimer = nullptr;
bool sessionWasActive = false;
bool placed = false;
}

void FkQtOpenChatWindow(QWidget *parent, bool activate)
{
	if (!chatWindow)
	{
		chatWindow = new ChatWindow(parent ? parent : (QWidget *)consoleWindow);
		placed = false;
	}
	chatWindow->refresh();
	if (!placed)
	{
		chatWindow->placeBesideMain();
		placed = true;
	}
	if (activate)
	{
		chatWindow->setAttribute(Qt::WA_ShowWithoutActivating, false);
		chatWindow->show();
		chatWindow->raise();
		chatWindow->activateWindow();
		if (chatWindow->input->isEnabled())
			chatWindow->input->setFocus();
	}
	else if (!chatWindow->isVisible())
	{
		chatWindow->setAttribute(Qt::WA_ShowWithoutActivating, true);
		chatWindow->show();
	}
}

void FkQtChatWindowInit(consoleWin_t *win)
{
	if (chatTimer)
		return;
	chatTimer = new QTimer(win);
	QObject::connect(chatTimer, &QTimer::timeout, win, [win] {
		const bool active = FkQtNetActive();
		if (active && !sessionWasActive && FK_ChatGetAutoOpenWindow())
			FkQtOpenChatWindow(win, false);
		sessionWasActive = active;
		if (chatWindow)
			chatWindow->refresh();
	});
	chatTimer->start(150);
}

void FkQtChatWindowEmuPoll(void)
{
	static std::chrono::steady_clock::time_point next;
	const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
	if (now < next)
		return;
	next = now + std::chrono::milliseconds(200);
	canSend = FK_NetChatWindowCanSend();
}
