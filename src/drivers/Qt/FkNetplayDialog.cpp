// FCEUXK Qt native netplay dialogs (see FkNetplayDialog.h).
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING); GPL-3.0-or-later when
// linked with wolfSSL. Mirrors drivers/win/fk_netplay.cpp; dialog design ported from VirtuaNES-K's
// KDialogs.cpp by the same author.

// netglue.h first: Qt defines "slots" as a macro, and LobbyInfo has a member of that name.
#include "../../fceuxk/netglue.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialog>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QIntValidator>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QTextStream>
#include <QTimer>
#include <QVBoxLayout>

#include "Qt/FkNetplayDialog.h"
#include "Qt/FkNetplay.h"
#include "Qt/FkCore.h"
#include "Qt/ConsoleWindow.h"
#include "Qt/fceuWrapper.h"

#include "../../fceu.h"
#include "../../fceuxk/session.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <thread>
#include <vector>

// The code below uses LobbyInfo::slots and declares no Qt slots.
#ifdef slots
#undef slots
#endif

using namespace fceuxk::net;

namespace
{
QString Q(const std::string &s) { return QString::fromUtf8(s.data(), (int)s.size()); }
std::string U(const QString &s) { return std::string(s.toUtf8().constData()); }

int Clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

Choice ChoiceAt(int packed, int index)
{
	const int v = (packed >> (2 * index)) & 3;
	return v == 1 ? Choice::Prefer : v == 2 ? Choice::Disallow : Choice::Allow;
}

void SetChoiceAt(int &packed, int index, int choice)
{
	packed = (packed & ~(3 << (2 * index))) | (Clamp(choice, 0, 2) << (2 * index));
}

EncryptionSettings EncryptionFromOptions(void)
{
	const FkQtNetOptions &o = FkQtNetGetOptions();
	EncryptionSettings e;
	e.level = (Encryption)Clamp(o.encryption, 0, 2);
	e.force = o.forceEncryption;
	for (int i = 0; i < kCipherCount; i++)
		e.ciphers[i] = ChoiceAt(o.ciphers, i);
	for (int i = 0; i < kGroupCount; i++)
		e.groups[i] = ChoiceAt(o.groups, i);
	e.certificateFile = o.certificate;
	e.privateKeyFile = o.privateKey.empty() ? o.certificate : o.privateKey;
	e.fallbackToGeneratedCertificate = o.certFallback;
	return e;
}

void SetLabel(QLabel *label, const QString &text)
{
	if (label && label->text() != text)
		label->setText(text);
}

void SetEdit(QLineEdit *edit, const QString &text)
{
	if (edit && edit->text() != text)
		edit->setText(text);
}

void Enable(QWidget *w, bool on)
{
	if (w && w->isEnabled() != on)
		w->setEnabled(on);
}

QPushButton *NewButton(const QString &text, const char *name)
{
	QPushButton *b = new QPushButton(text);
	b->setObjectName(name);
	b->setAutoDefault(false);
	return b;
}

QCheckBox *NewCheck(const QString &text, const char *name)
{
	QCheckBox *c = new QCheckBox(text);
	c->setObjectName(name);
	return c;
}

// The netplay state the dialogs show. The emulator thread captures it (FkQtNetUpdateSnapshot, with
// the emulator lock it already holds), so refreshing the dialogs does not compete with emulation
// for the emulator lock.
struct Snapshot
{
	bool active, inGame, host;
	LobbyInfo lobby;
	std::string status;
	Snapshot() : active(false), inGame(false), host(false) {}
};

std::mutex snapshotLock;
Snapshot snapshot;

Snapshot TakeSnapshot(void)
{
	std::lock_guard<std::mutex> lock(snapshotLock);
	return snapshot;
}

// Waiting-games selection (fingerprint pinning for the join).
std::vector<ListedGame> listedGames;
std::string listedAddress, listedFingerprint;
int listedTransport = -1;
bool trustOpen = false;
std::atomic<bool> appClosing(false);

class NetplayDialog;
class SecurityDialog;
class AdvancedDialog;
class WaitingDialog;
QPointer<NetplayDialog> netDialog;
QPointer<SecurityDialog> securityDialog;
QPointer<AdvancedDialog> advancedDialog;
QPointer<WaitingDialog> waitingDialog;
QTimer *refreshTimer = nullptr;

void RefreshAll(void);

// Closing hides the window; the session continues.
class FkDialog : public QDialog
{
public:
	explicit FkDialog(QWidget *parent) : QDialog(parent) { setModal(false); }
	void showFront(void)
	{
		show();
		raise();
		activateWindow();
	}

protected:
	void closeEvent(QCloseEvent *event) override
	{
		hide();
		event->ignore();
	}
	void reject() override { hide(); }
};

// ---- Network Play -------------------------------------------------------------------------------
class NetplayDialog : public FkDialog
{
public:
	QRadioButton *hostRadio, *joinRadio;
	QCheckBox *spectate, *lateJoin, *rollback, *romTransfer, *stateTransfer, *startState, *spectators, *sameDelay;
	QLineEdit *port, *address, *nick, *chatInput;
	QComboBox *maxPlayers, *protocol, *delay;
	QLabel *delayLabel, *names[kMaxPlayers], *pings[kMaxPlayers], *status;
	QPlainTextEdit *chatLog;
	QPushButton *chatSend, *openSecurity, *openDirectory, *connectButton, *cancelButton;

	explicit NetplayDialog(QWidget *parent) : FkDialog(parent)
	{
		setObjectName("fkNetDialog");
		setWindowTitle(tr("Network Play"));
		QVBoxLayout *layout = new QVBoxLayout(this);

		QGridLayout *top = new QGridLayout();
		hostRadio = new QRadioButton(tr("Host game"));
		hostRadio->setObjectName("fkNetHost");
		joinRadio = new QRadioButton(tr("Join by address"));
		joinRadio->setObjectName("fkNetJoin");
		spectate = NewCheck(tr("Join as spectator"), "fkNetSpectate");
		lateJoin = NewCheck(tr("Allow joins while playing"), "fkNetLateJoin");
		rollback = NewCheck(tr("Rollback"), "fkNetRollback");
		port = new QLineEdit();
		port->setObjectName("fkNetPort");
		port->setValidator(new QIntValidator(0, 65535, port));
		port->setMaxLength(5);
		maxPlayers = new QComboBox();
		maxPlayers->setObjectName("fkNetMaxPlayers");
		for (int p = 2; p <= kMaxPlayers; p++)
			maxPlayers->addItem(QString::number(p));
		address = new QLineEdit();
		address->setObjectName("fkNetAddress");
		address->setMaxLength(255);
		address->setPlaceholderText(tr("host or host:port"));
		nick = new QLineEdit();
		nick->setObjectName("fkNetNick");
		nick->setMaxLength(kNickLimit);
		romTransfer = NewCheck(tr("Allow ROM transfer"), "fkNetRom");
		stateTransfer = NewCheck(tr("Allow state transfer"), "fkNetState");
		protocol = new QComboBox();
		protocol->setObjectName("fkNetProtocol");
		protocol->addItem("TCP");
		protocol->addItem("UDP");
		startState = NewCheck(tr("Start from current state"), "fkNetStartState");
		spectators = NewCheck(tr("Allow spectators"), "fkNetSpectators");

		QHBoxLayout *portRow = new QHBoxLayout();
		portRow->addWidget(port, 1);
		portRow->addWidget(new QLabel(tr("Max players")));
		portRow->addWidget(maxPlayers);
		top->addWidget(hostRadio, 0, 0);
		top->addWidget(new QLabel(tr("Port")), 0, 1);
		top->addLayout(portRow, 0, 2);
		top->addWidget(joinRadio, 1, 0);
		top->addWidget(new QLabel(tr("Host address")), 1, 1);
		top->addWidget(address, 1, 2);
		top->addWidget(spectate, 2, 0);
		top->addWidget(rollback, 2, 1, 1, 2);
		top->addWidget(lateJoin, 3, 0);
		top->addWidget(new QLabel(tr("Nickname")), 3, 1);
		top->addWidget(nick, 3, 2);
		QHBoxLayout *protoRow = new QHBoxLayout();
		protoRow->addWidget(stateTransfer, 1);
		protoRow->addWidget(new QLabel(tr("Protocol")));
		protoRow->addWidget(protocol);
		top->addWidget(romTransfer, 4, 0);
		top->addLayout(protoRow, 4, 1, 1, 2);
		top->addWidget(spectators, 5, 0);
		top->addWidget(startState, 5, 1, 1, 2);
		layout->addLayout(top);

		QGroupBox *delayBox = new QGroupBox(tr("Input delay and ping"));
		QGridLayout *dg = new QGridLayout(delayBox);
		sameDelay = NewCheck(tr("Same delay for everyone"), "fkNetSameDelay");
		delayLabel = new QLabel(tr("Your delay"));
		delayLabel->setObjectName("fkNetDelayLabel");
		delay = new QComboBox();
		delay->setObjectName("fkNetDelay");
		delay->addItem(tr("Auto"));
		for (int n = 0; n <= kMaxDelay; n++)
			delay->addItem(n == 1 ? tr("1 frame") : tr("%1 frames").arg(n));
		dg->addWidget(sameDelay, 0, 0, 1, 2);
		dg->addWidget(delayLabel, 0, 2, Qt::AlignRight);
		dg->addWidget(delay, 0, 3);
		for (int p = 0; p < kMaxPlayers; p++)
		{
			names[p] = new QLabel(p == 0 ? tr("P1 (host)") : QString("P%1").arg(p + 1));
			names[p]->setObjectName(QString("fkNetName%1").arg(p + 1));
			pings[p] = new QLabel("--");
			pings[p]->setObjectName(QString("fkNetPing%1").arg(p + 1));
			names[p]->setMinimumWidth(110);
			dg->addWidget(names[p], 1, p);
			dg->addWidget(pings[p], 2, p);
		}
		layout->addWidget(delayBox);

		status = new QLabel();
		status->setObjectName("fkNetStatus");
		status->setWordWrap(true);
		status->setMinimumHeight(32);
		layout->addWidget(status);

		QGroupBox *chatBox = new QGroupBox(tr("Chat"));
		QVBoxLayout *cv = new QVBoxLayout(chatBox);
		chatLog = new QPlainTextEdit();
		chatLog->setObjectName("fkNetChatLog");
		chatLog->setReadOnly(true);
		chatLog->setMaximumBlockCount(400);
		chatLog->setMinimumHeight(90);
		cv->addWidget(chatLog);
		QHBoxLayout *chatRow = new QHBoxLayout();
		chatInput = new QLineEdit();
		chatInput->setObjectName("fkNetChatInput");
		chatInput->setMaxLength(kChatLimit);
		chatSend = NewButton(tr("Send"), "fkNetChatSend");
		chatRow->addWidget(chatInput, 1);
		chatRow->addWidget(chatSend);
		cv->addLayout(chatRow);
		layout->addWidget(chatBox, 1);

		QHBoxLayout *buttons = new QHBoxLayout();
		openSecurity = NewButton(tr("Encryption..."), "fkNetOpenSecurity");
		openDirectory = NewButton(tr("Waiting games..."), "fkNetOpenDirectory");
		connectButton = NewButton(tr("Connect"), "fkNetConnect");
		connectButton->setDefault(true);
		cancelButton = NewButton(tr("Close"), "fkNetCancel");
		buttons->addWidget(openSecurity);
		buttons->addWidget(openDirectory);
		buttons->addStretch(1);
		buttons->addWidget(connectButton);
		buttons->addWidget(cancelButton);
		layout->addLayout(buttons);

		load();

		connect(hostRadio, &QRadioButton::toggled, this, [this] {
			if (!FkQtNetActive())
			{
				const FkQtNetOptions &o = FkQtNetGetOptions();
				showDelay(hostRadio->isChecked() ? o.hostDelay : o.guestDelay);
			}
			RefreshAll();
		});
		connect(sameDelay, &QCheckBox::toggled, this, [this](bool on) {
			FkQtNetGetOptions().sameDelay = on;
			FkQtNetStoreOptions();
			{
				FCEU_WRAPPER_SCOPED_LOCK();
				if (FK_NetActive() && FK_NetIsHost() && FK_NetSession())
					FK_NetSession()->SetSeparateDelay(!on);
			}
			RefreshAll();
		});
		connect(delay, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
			const int d = chosenDelay();
			FkQtNetOptions &o = FkQtNetGetOptions();
			if (hostRadio->isChecked())
				o.hostDelay = d;
			else
				o.guestDelay = d;
			FkQtNetStoreOptions();
			FCEU_WRAPPER_SCOPED_LOCK();
			if (FK_NetActive() && FK_NetSession())
				FK_NetSession()->SetInputDelay(d);
		});
		connect(stateTransfer, &QCheckBox::toggled, this, [] { RefreshAll(); });
		connect(maxPlayers, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [](int) { RefreshAll(); });
		connect(connectButton, &QPushButton::clicked, this, [this] { connectOrStart(); });
		connect(cancelButton, &QPushButton::clicked, this, [this] { cancelOrClose(); });
		connect(chatSend, &QPushButton::clicked, this, [this] { sendChat(); });
		connect(chatInput, &QLineEdit::returnPressed, this, [this] { sendChat(); });
		connect(openSecurity, &QPushButton::clicked, this, [this] { FkQtOpenNetplayEncryptionDialog(parentWidget()); });
		connect(openDirectory, &QPushButton::clicked, this, [this] { FkQtOpenWaitingGamesDialog(parentWidget()); });
	}

	void load(void)
	{
		const FkQtNetOptions &o = FkQtNetGetOptions();
		FkQtSetChecked(hostRadio, o.host);
		FkQtSetChecked(joinRadio, !o.host);
		port->setText(QString::number(Clamp(o.port, 1024, 65535)));
		address->setText(Q(o.address));
		std::string n;
		{
			FCEU_WRAPPER_SCOPED_LOCK();
			n = FK_GetNetplayNickname();
		}
		if (n.empty())
			n = o.nick;
		nick->setText(Q(n));
		maxPlayers->blockSignals(true);
		maxPlayers->setCurrentIndex(Clamp(o.maxPlayers, 2, kMaxPlayers) - 2);
		maxPlayers->blockSignals(false);
		protocol->setCurrentIndex(o.udp ? 1 : 0);
		showDelay(o.host ? o.hostDelay : o.guestDelay);
		FkQtSetChecked(spectate, o.spectate);
		FkQtSetChecked(lateJoin, o.lateJoin);
		FkQtSetChecked(rollback, o.rollback);
		FkQtSetChecked(romTransfer, o.romTransfer);
		FkQtSetChecked(stateTransfer, o.stateTransfer);
		FkQtSetChecked(startState, o.startState);
		FkQtSetChecked(spectators, o.spectators);
		FkQtSetChecked(sameDelay, o.sameDelay);
		status->setText(EncryptionAvailable() ? tr("Host a game or join one by address.") :
			tr("Host a game or join one by address (no TLS in this build)."));
	}

	int chosenDelay(void) const
	{
		const int sel = delay->currentIndex();
		return sel <= 0 ? -1 : Clamp(sel - 1, 0, kMaxDelay);
	}

	void showDelay(int d)
	{
		delay->blockSignals(true);
		delay->setCurrentIndex(d < 0 ? 0 : Clamp(d, 0, kMaxDelay) + 1);
		delay->blockSignals(false);
	}

	void appendChat(const QString &line)
	{
		chatLog->appendPlainText(line);
		chatLog->verticalScrollBar()->setValue(chatLog->verticalScrollBar()->maximum());
	}

	FK_NetOptions readOptions(void)
	{
		FK_NetOptions o;
		FkQtNetOptions &cfg = FkQtNetGetOptions();
		o.host = hostRadio->isChecked();
		o.nick = U(nick->text().trimmed());
		o.transport = protocol->currentIndex() == 1 ? Transport::Udp : Transport::Tcp;
		bool parsed = false;
		const int p = port->text().trimmed().toInt(&parsed);
		o.port = parsed ? p : -1;
		o.inputDelay = chosenDelay();
		o.allowRomTransfer = romTransfer->isChecked();
		o.allowStateTransfer = stateTransfer->isChecked();
		o.encryption = EncryptionFromOptions();
		o.maxPlayers = maxPlayers->currentIndex() + 2;
		o.sameDelay = sameDelay->isChecked();
		o.allowSpectators = spectators->isChecked();
		o.allowLateJoin = lateJoin->isChecked();
		o.startFromState = startState->isChecked() && o.allowStateTransfer;
		o.rollback = rollback->isChecked();
		o.listGame = cfg.listGame;
		o.directory = cfg.directory;
		o.directoryTls = cfg.directoryTls;
		o.address = U(address->text().trimmed());
		o.spectate = spectate->isChecked();
		if (!o.host && o.address == listedAddress && listedTransport == (int)o.transport)
			o.expectedFingerprint = listedFingerprint;

		cfg.host = o.host;
		cfg.udp = o.transport == Transport::Udp;
		if (parsed && p >= 1024 && p <= 65535)
			cfg.port = p;
		if (o.host)
			cfg.hostDelay = o.inputDelay;
		else
			cfg.guestDelay = o.inputDelay;
		cfg.romTransfer = o.allowRomTransfer;
		cfg.stateTransfer = o.allowStateTransfer;
		cfg.maxPlayers = o.maxPlayers;
		cfg.sameDelay = o.sameDelay;
		cfg.spectators = o.allowSpectators;
		cfg.lateJoin = o.allowLateJoin;
		cfg.startState = startState->isChecked();
		cfg.rollback = o.rollback;
		cfg.spectate = o.spectate;
		cfg.address = o.address;
		if (!o.nick.empty())
		{
			cfg.nick = o.nick;
			FCEU_WRAPPER_SCOPED_LOCK();
			FK_SetNetplayNickname(o.nick.c_str());
		}
		FkQtNetStoreOptions();
		return o;
	}

	void connectOrStart(void)
	{
		std::string error;
		bool active, isHost;
		{
			FCEU_WRAPPER_SCOPED_LOCK();
			active = FK_NetActive();
			isHost = FK_NetIsHost();
			if (active && isHost && !FK_NetStartGame(error))
				status->setText(Q(error));
			FkQtNetUpdateSnapshot(true);
		}
		if (active)
		{
			RefreshAll();
			return;
		}
		const FK_NetOptions options = readOptions();
		bool ok;
		{
			FCEU_WRAPPER_SCOPED_LOCK();
			if (options.host && !GameInfo)
			{
				status->setText(tr("Open the game to host first (File > Open ROM)."));
				return;
			}
			ok = FK_NetBegin(options, error);
		}
		if (!ok)
		{
			status->setText(Q(error));
			return;
		}
		chatLog->clear();
		appendChat(options.host ? tr("* Hosting.") : tr("* Joining %1.").arg(Q(options.address)));
		RefreshAll();
	}

	void cancelOrClose(void)
	{
		if (FkQtNetActive())
		{
			const bool inGame = TakeSnapshot().inGame;
			if (inGame)
			{
				QMessageBox box(QMessageBox::Question, tr("Network Play"), tr("Leave the online game?"),
					QMessageBox::Yes | QMessageBox::No, this);
				box.setObjectName("fkNetLeave");
				box.button(QMessageBox::Yes)->setObjectName("fkNetLeaveYes");
				box.button(QMessageBox::No)->setObjectName("fkNetLeaveNo");
				if (box.exec() != QMessageBox::Yes)
					return;
			}
			FkQtNetRequestEnd("You left the session.");
		}
		else
			hide();
	}

	void sendChat(void)
	{
		const QString text = chatInput->text();
		if (text.trimmed().isEmpty())
			return;
		{
			FCEU_WRAPPER_SCOPED_LOCK();
			FK_NetSendChat(U(text));
		}
		chatInput->clear();
	}

	void refresh(const Snapshot &s)
	{
		const bool active = s.active;
		const bool idle = !active;
		const LobbyInfo &lobby = s.lobby;
		const bool host = idle ? hostRadio->isChecked() : lobby.host;
		const bool running = s.inGame;
		const bool starting = active && (lobby.starting || lobby.phase == Phase::Starting || running);

		Enable(hostRadio, idle);
		Enable(joinRadio, idle);
		Enable(port, idle && host);
		Enable(protocol, idle);
		Enable(maxPlayers, idle && host);
		Enable(address, idle && !host);
		Enable(nick, idle);
		Enable(romTransfer, idle);
		Enable(stateTransfer, idle);
		Enable(startState, idle && host && stateTransfer->isChecked());
		Enable(spectators, idle && host);
		Enable(spectate, idle && !host);
		Enable(lateJoin, idle && host);
		Enable(rollback, idle && host);

		const int maxP = idle ? maxPlayers->currentIndex() + 2 : lobby.maxPlayers;
		const bool canSeparate = maxP > 2 && (idle || lobby.players > 2 || lobby.phase == Phase::Lobby);
		const bool separate = idle ? (canSeparate && !sameDelay->isChecked()) : lobby.separateDelay;
		if (!idle)
			FkQtSetChecked(sameDelay, !separate);
		Enable(sameDelay, host && maxP > 2 && !starting);
		const bool guestMayChoose = idle || (lobby.selfSlot > 0 && lobby.selfSlot < kMaxPlayers && separate && !starting);
		Enable(delay, host ? !starting : guestMayChoose);
		SetLabel(delayLabel, host && !separate ? tr("Shared delay") : tr("Your delay"));

		for (int p = 0; p < kMaxPlayers; p++)
		{
			const PlayerInfo &pi = lobby.slots[p];
			QString name = QString("P%1").arg(p + 1);
			if (p == 0)
				name += tr(" (host)");
			if (active && pi.present && !pi.nick.empty())
				name = QString("P%1 ").arg(p + 1) + Q(pi.nick);
			SetLabel(names[p], name);
			QString text = "--";
			if (active && pi.present)
			{
				if (p == lobby.selfSlot && lobby.host)
					text = pi.delayChoice < 0 ? tr("host, Auto") : tr("host");
				else if (pi.pingMs >= 0)
					text = tr("%1 ms").arg(pi.pingMs);
				else
					text = "...";
				if (running && pi.delay >= 0)
					text += tr(", %1 fr").arg(pi.delay);
				if (pi.needsRom)
					text += tr(", ROM");
			}
			SetLabel(pings[p], text);
		}

		connectButton->setText(active && lobby.host ? tr("Start game") : tr("Connect"));
		Enable(connectButton, idle || (lobby.host && !starting && lobby.canStart));
		cancelButton->setText(idle ? tr("Close") : tr("Disconnect"));
		const bool canChat = active && lobby.selfSlot >= 0 && lobby.selfSlot < kMaxPlayers;
		Enable(chatInput, canChat);
		Enable(chatSend, canChat);
		if (active)
			SetLabel(status, Q(s.status));
	}
};

// ---- Netplay Encryption -------------------------------------------------------------------------
class SecurityDialog : public FkDialog
{
public:
	QComboBox *level;
	QCheckBox *force;
	QLineEdit *fingerprint;
	QPlainTextEdit *connections;
	QLabel *note;
	QPushButton *advanced, *closeButton;

	explicit SecurityDialog(QWidget *parent) : FkDialog(parent)
	{
		setObjectName("fkNetSecurityDialog");
		setWindowTitle(tr("Netplay Encryption"));
		QVBoxLayout *layout = new QVBoxLayout(this);
		QHBoxLayout *row = new QHBoxLayout();
		level = new QComboBox();
		level->setObjectName("fkNetEncryption");
		for (int i = 0; i <= 2; i++)
			level->addItem(EncryptionName((Encryption)i));
		force = NewCheck(tr("Force Encryption"), "fkNetForce");
		row->addWidget(new QLabel(tr("Encryption")));
		row->addWidget(level);
		row->addSpacing(12);
		row->addWidget(force);
		row->addStretch(1);
		layout->addLayout(row);
		QHBoxLayout *fp = new QHBoxLayout();
		fingerprint = new QLineEdit();
		fingerprint->setObjectName("fkNetFingerprint");
		fingerprint->setReadOnly(true);
		fingerprint->setMinimumWidth(480);
		fp->addWidget(new QLabel(tr("Fingerprint")));
		fp->addWidget(fingerprint, 1);
		layout->addLayout(fp);
		layout->addWidget(new QLabel(tr("Connections")));
		connections = new QPlainTextEdit();
		connections->setObjectName("fkNetConnections");
		connections->setReadOnly(true);
		connections->setLineWrapMode(QPlainTextEdit::NoWrap);
		connections->setMinimumHeight(80);
		layout->addWidget(connections, 1);
		note = new QLabel();
		note->setObjectName("fkNetSecurityNote");
		note->setWordWrap(true);
		layout->addWidget(note);
		QHBoxLayout *buttons = new QHBoxLayout();
		advanced = NewButton(tr("Advanced..."), "fkNetOpenAdvanced");
		closeButton = NewButton(tr("Close"), "fkNetSecurityClose");
		buttons->addWidget(advanced);
		buttons->addStretch(1);
		buttons->addWidget(closeButton);
		layout->addLayout(buttons);

		const FkQtNetOptions &o = FkQtNetGetOptions();
		level->setCurrentIndex(Clamp(o.encryption, 0, 2));
		FkQtSetChecked(force, o.forceEncryption);
		connect(level, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
			if (FkQtNetActive())
				return;
			FkQtNetGetOptions().encryption = Clamp(index, 0, 2);
			FkQtNetStoreOptions();
		});
		connect(force, &QCheckBox::toggled, this, [](bool on) {
			if (!FkQtNetActive())
			{
				FkQtNetGetOptions().forceEncryption = on;
				FkQtNetStoreOptions();
			}
			RefreshAll();
		});
		connect(advanced, &QPushButton::clicked, this, [this] { FkQtOpenNetplayAdvancedDialog(parentWidget()); });
		connect(closeButton, &QPushButton::clicked, this, [this] { hide(); });
	}

	void refresh(const Snapshot &s)
	{
		const bool idle = !s.active;
		const bool tls = EncryptionAvailable();
		Enable(level, idle && tls);
		Enable(force, idle && tls);
		const LobbyInfo &lobby = s.lobby;
		if (!idle)
		{
			level->blockSignals(true);
			level->setCurrentIndex((int)lobby.encryption);
			level->blockSignals(false);
			std::string fp = lobby.hostFingerprint;
			if (fp.empty())
				fp = lobby.pendingFingerprint;
			SetEdit(fingerprint, Q(fp));
			std::string info;
			for (size_t i = 0; i < lobby.connections.size(); i++)
			{
				const PeerSecurity &c = lobby.connections[i];
				if (!info.empty())
					info += "\n";
				info += c.label + "  " + c.transport + "  " + c.security;
			}
			const QString text = info.empty() ? tr("No peers connected.") : Q(info);
			if (connections->toPlainText() != text)
				connections->setPlainText(text);
			SetLabel(note, tr("Level now: %1%2%3%4").arg(EncryptionName(lobby.encryption))
				.arg(lobby.encryptionReady ? tr(" (locked)") : QString())
				.arg(lobby.forcedByPeer ? tr(", forced by a peer") : QString())
				.arg(lobby.customCertificateFailed ? tr(", generated certificate (the custom one failed)") : QString()));
		}
		else
		{
			const FkQtNetOptions &o = FkQtNetGetOptions();
			level->blockSignals(true);
			level->setCurrentIndex(Clamp(o.encryption, 0, 2));
			level->blockSignals(false);
			SetEdit(fingerprint, Q(listedFingerprint));
			if (connections->toPlainText() != tr("Not connected."))
				connections->setPlainText(tr("Not connected."));
			SetLabel(note, !tls ? tr("This build has no TLS support.") : o.forceEncryption ?
				tr("Force Encryption: peers that disagree with this level are refused.") :
				tr("The host's level applies unless a peer forces encryption."));
		}
	}
};

// ---- Advanced Encryption ------------------------------------------------------------------------
const char *const kChoiceNames[] = { "Allow", "Prefer", "Disallow" };

class AdvancedDialog : public FkDialog
{
public:
	QComboBox *ciphers[kCipherCount], *groups[kGroupCount];
	QPushButton *certificate, *closeButton;
	QLabel *certStatus, *algoStatus;
	QCheckBox *fallback;

	explicit AdvancedDialog(QWidget *parent) : FkDialog(parent)
	{
		setObjectName("fkNetAdvancedDialog");
		setWindowTitle(tr("Advanced Encryption"));
		QVBoxLayout *layout = new QVBoxLayout(this);
		QHBoxLayout *columns = new QHBoxLayout();
		QVBoxLayout *left = new QVBoxLayout();
		QGroupBox *cipherBox = new QGroupBox(tr("Cipher suites"));
		QGridLayout *cg = new QGridLayout(cipherBox);
		const FkQtNetOptions &o = FkQtNetGetOptions();
		for (int i = 0; i < kCipherCount; i++)
		{
			QLabel *name = new QLabel(CipherName(i));
			name->setObjectName(QString("fkNetCipherName%1").arg(i));
			ciphers[i] = new QComboBox();
			ciphers[i]->setObjectName(QString("fkNetCipher%1").arg(i));
			for (int c = 0; c < 3; c++)
				ciphers[i]->addItem(tr(kChoiceNames[c]));
			ciphers[i]->setCurrentIndex((int)ChoiceAt(o.ciphers, i));
			cg->addWidget(name, i, 0);
			cg->addWidget(ciphers[i], i, 1);
			connect(ciphers[i], QOverload<int>::of(&QComboBox::currentIndexChanged), this, [i](int sel) {
				if (FkQtNetActive())
					return;
				SetChoiceAt(FkQtNetGetOptions().ciphers, i, sel);
				FkQtNetStoreOptions();
				RefreshAll();
			});
		}
		left->addWidget(cipherBox);
		QHBoxLayout *certRow = new QHBoxLayout();
		certificate = NewButton(tr("Certificate..."), "fkNetCertificate");
		certRow->addWidget(new QLabel(tr("Host certificate")));
		certRow->addStretch(1);
		certRow->addWidget(certificate);
		left->addLayout(certRow);
		certStatus = new QLabel();
		certStatus->setObjectName("fkNetCertStatus");
		certStatus->setWordWrap(true);
		certStatus->setMaximumWidth(300);
		left->addWidget(certStatus);
		fallback = NewCheck(tr("Use a generated certificate if it fails"), "fkNetCertFallback");
		FkQtSetChecked(fallback, o.certFallback);
		left->addWidget(fallback);
		left->addStretch(1);
		columns->addLayout(left);

		QGroupBox *groupBox = new QGroupBox(tr("Key exchange groups"));
		QGridLayout *gg = new QGridLayout(groupBox);
		for (int i = 0; i < kGroupCount; i++)
		{
			QLabel *name = new QLabel(GroupName(i));
			name->setObjectName(QString("fkNetGroupName%1").arg(i));
			if (i < 3)
			{
				// Hybrid ML-KEM groups (post-quantum), as in VirtuaNES-K.
				const QColor bg = palette().color(QPalette::Window);
				const bool dark = bg.red() + bg.green() + bg.blue() < 384;
				name->setStyleSheet(dark ? "color: rgb(128, 234, 163);" : "color: rgb(0, 105, 52);");
			}
			groups[i] = new QComboBox();
			groups[i]->setObjectName(QString("fkNetGroup%1").arg(i));
			for (int c = 0; c < 3; c++)
				groups[i]->addItem(tr(kChoiceNames[c]));
			groups[i]->setCurrentIndex((int)ChoiceAt(o.groups, i));
			gg->addWidget(name, i, 0);
			gg->addWidget(groups[i], i, 1);
			connect(groups[i], QOverload<int>::of(&QComboBox::currentIndexChanged), this, [i](int sel) {
				if (FkQtNetActive())
					return;
				SetChoiceAt(FkQtNetGetOptions().groups, i, sel);
				FkQtNetStoreOptions();
				RefreshAll();
			});
		}
		columns->addWidget(groupBox);
		layout->addLayout(columns);
		algoStatus = new QLabel();
		algoStatus->setObjectName("fkNetAlgoStatus");
		layout->addWidget(algoStatus);
		QHBoxLayout *bottom = new QHBoxLayout();
		QLabel *hybrid = new QLabel(tr("Green highlights hybrid ML-KEM (post-quantum) key exchange."));
		bottom->addWidget(hybrid, 1);
		closeButton = NewButton(tr("Close"), "fkNetAdvancedClose");
		bottom->addWidget(closeButton);
		layout->addLayout(bottom);

		connect(certificate, &QPushButton::clicked, this, [this] { chooseCertificate(); });
		connect(fallback, &QCheckBox::toggled, this, [](bool on) {
			FkQtNetGetOptions().certFallback = on;
			FkQtNetStoreOptions();
		});
		connect(closeButton, &QPushButton::clicked, this, [this] { hide(); });
	}

	void chooseCertificate(void)
	{
		FkQtNetOptions &o = FkQtNetGetOptions();
		QMenu menu(this);
		menu.setObjectName("fkNetCertificateMenu");
		QAction *choose = menu.addAction(tr("Choose certificate and key..."));
		QAction *generated = menu.addAction(tr("Use generated certificate"));
		generated->setCheckable(true);
		generated->setChecked(o.certificate.empty());
		QAction *picked = menu.exec(certificate->mapToGlobal(QPoint(0, certificate->height())));
		if (picked == choose)
		{
			const QString filter = tr("PEM files (*.pem *.crt *.key);;All files (*)");
			const QString cert = QFileDialog::getOpenFileName(this, tr("Choose the certificate or full chain in PEM format"),
				Q(o.certificate), filter);
			if (cert.isEmpty())
				return;
			const QString key = QFileDialog::getOpenFileName(this,
				tr("Choose the private key, or the same PEM file if it contains both"),
				o.privateKey.empty() ? cert : Q(o.privateKey), filter);
			if (key.isEmpty())
				return;
			o.certificate = U(cert);
			o.privateKey = U(key);
		}
		else if (picked == generated)
		{
			o.certificate.clear();
			o.privateKey.clear();
		}
		else
			return;
		FkQtNetStoreOptions();
		RefreshAll();
	}

	void refresh(const Snapshot &s)
	{
		const FkQtNetOptions &o = FkQtNetGetOptions();
		const bool edit = !s.active && EncryptionAvailable();
		for (int i = 0; i < kCipherCount; i++)
			Enable(ciphers[i], edit);
		for (int i = 0; i < kGroupCount; i++)
			Enable(groups[i], edit);
		Enable(certificate, edit);
		Enable(fallback, edit);
		bool cipher = false, group = false;
		for (int i = 0; i < kCipherCount; i++)
			cipher |= ChoiceAt(o.ciphers, i) != Choice::Disallow;
		for (int i = 0; i < kGroupCount; i++)
			group |= ChoiceAt(o.groups, i) != Choice::Disallow;
		SetLabel(algoStatus, !cipher ? tr("Allow at least one cipher suite.") :
			!group ? tr("Allow at least one key exchange group.") : QString());
		SetLabel(certStatus, !o.certificate.empty() ? tr("Custom certificate: %1").arg(Q(o.certificate)) :
			tr("A certificate is generated for each hosted game; guests trust it on first use."));
	}
};

// ---- Waiting Games ------------------------------------------------------------------------------
class WaitingDialog : public FkDialog
{
public:
	QLineEdit *directory;
	QCheckBox *tls, *listGame;
	QPushButton *refreshButton, *join, *closeButton;
	QListWidget *games;
	QLabel *status;
	bool listing = false;

	explicit WaitingDialog(QWidget *parent) : FkDialog(parent)
	{
		setObjectName("fkNetWaitingDialog");
		setWindowTitle(tr("Waiting Games"));
		QVBoxLayout *layout = new QVBoxLayout(this);
		QHBoxLayout *row = new QHBoxLayout();
		directory = new QLineEdit();
		directory->setObjectName("fkNetDirectory");
		directory->setMaxLength(127);
		directory->setPlaceholderText(tr("host or host:port"));
		tls = NewCheck(tr("TLS directory"), "fkNetDirectoryTls");
		refreshButton = NewButton(tr("Refresh"), "fkNetRefresh");
		row->addWidget(new QLabel(tr("Directory")));
		row->addWidget(directory, 1);
		row->addWidget(tls);
		row->addWidget(refreshButton);
		layout->addLayout(row);
		listGame = NewCheck(tr("List my game when hosting"), "fkNetListGame");
		layout->addWidget(listGame);
		games = new QListWidget();
		games->setObjectName("fkNetGames");
		games->setMinimumSize(560, 120);
		layout->addWidget(games, 1);
		QHBoxLayout *bottom = new QHBoxLayout();
		status = new QLabel();
		status->setObjectName("fkNetDirectoryStatus");
		status->setWordWrap(true);
		join = NewButton(tr("Join"), "fkNetJoinListed");
		closeButton = NewButton(tr("Close"), "fkNetWaitingClose");
		bottom->addWidget(status, 1);
		bottom->addWidget(join);
		bottom->addWidget(closeButton);
		layout->addLayout(bottom);

		const FkQtNetOptions &o = FkQtNetGetOptions();
		directory->setText(Q(o.directory));
		FkQtSetChecked(tls, o.directoryTls && EncryptionAvailable());
		FkQtSetChecked(listGame, o.listGame);

		connect(refreshButton, &QPushButton::clicked, this, [this] { refreshList(); });
		connect(tls, &QCheckBox::toggled, this, [this] { readFields(); });
		connect(listGame, &QCheckBox::toggled, this, [this] { readFields(); });
		connect(directory, &QLineEdit::editingFinished, this, [this] { readFields(); });
		connect(directory, &QLineEdit::textChanged, this, [this] { readFields(); });
		connect(games, &QListWidget::currentRowChanged, this, [this](int) { select(false); });
		connect(games, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *) { select(true); });
		connect(join, &QPushButton::clicked, this, [this] { select(true); });
		connect(closeButton, &QPushButton::clicked, this, [this] {
			readFields();
			hide();
		});
	}

	void readFields(void)
	{
		if (FkQtNetActive())
			return;
		FkQtNetOptions &o = FkQtNetGetOptions();
		o.directory = U(directory->text().trimmed());
		o.directoryTls = tls->isChecked();
		o.listGame = listGame->isChecked();
		FkQtNetStoreOptions();
	}

	void refreshList(void)
	{
		if (listing)
			return;
		readFields();
		const std::string dir = U(directory->text().trimmed());
		if (dir.empty())
		{
			status->setText(tr("Enter the waiting-games directory address."));
			return;
		}
		listing = true;
		status->setText(tr("Reading the waiting games..."));
		const bool useTls = tls->isChecked();
		QPointer<WaitingDialog> self(this);
		try
		{
			std::thread([dir, useTls, self]() {
				std::shared_ptr<std::vector<ListedGame> > result = std::make_shared<std::vector<ListedGame> >();
				std::string error;
				const bool ok = ListGames(dir, useTls, *result, error);
				if (appClosing)
					return;
				QMetaObject::invokeMethod(qApp, [self, result, ok, error] {
					if (self)
						self->showListed(ok, *result, error);
				}, Qt::QueuedConnection);
			}).detach();
		}
		catch (...)
		{
			listing = false;
			status->setText(tr("Could not start the directory request."));
		}
		RefreshAll();
	}

	void showListed(bool ok, const std::vector<ListedGame> &result, const std::string &error)
	{
		listing = false;
		games->clear();
		listedGames.clear();
		if (!ok)
		{
			status->setText(error.empty() ? tr("Could not read the waiting-game directory.") : Q(error));
			RefreshAll();
			return;
		}
		listedGames = result;
		for (size_t i = 0; i < listedGames.size(); i++)
		{
			const ListedGame &gm = listedGames[i];
			QString counts;
			if (gm.maxPlayers)
				counts = QString(" (%1/%2)").arg(gm.players).arg(gm.maxPlayers);
			const QString row = (gm.title.empty() ? tr("(untitled)") : Q(gm.title)) + " - " + Q(gm.nick) + counts + "  " +
				(gm.transport == Transport::Udp ? "UDP" : "TCP") + "  " + EncryptionName(gm.encryption) +
				(gm.forced ? tr(" (forced)") : QString()) + "  " + Q(gm.address);
			games->addItem(row);
		}
		status->setText(listedGames.empty() ? tr("No games are waiting.") : tr("Select a game to join."));
		RefreshAll();
	}

	void select(bool joinNow)
	{
		const int row = games->currentRow();
		if (row < 0 || (size_t)row >= listedGames.size())
			return;
		const ListedGame gm = listedGames[row];
		listedAddress = gm.address;
		listedFingerprint = gm.fingerprint;
		listedTransport = (int)gm.transport;
		RefreshAll();
		if (!joinNow || FkQtNetActive())
			return;
		FkQtOpenNetplayDialog(parentWidget());
		NetplayDialog *d = netDialog;
		if (!d)
			return;
		d->joinRadio->setChecked(true);
		d->address->setText(Q(gm.address));
		d->protocol->setCurrentIndex(gm.transport == Transport::Udp ? 1 : 0);
		d->showDelay(FkQtNetGetOptions().guestDelay);
		d->connectOrStart();
	}

	void refresh(const Snapshot &s)
	{
		const bool idle = !s.active;
		Enable(refreshButton, !listing);
		Enable(listGame, idle);
		Enable(directory, idle && !listing);
		Enable(tls, idle && !listing && EncryptionAvailable());
		Enable(join, idle && games->currentRow() >= 0);
		if (!idle && s.host && !s.lobby.directoryStatus.empty())
			SetLabel(status, tr("Your game: %1").arg(Q(s.lobby.directoryStatus)));
	}
};

void RefreshAll(void)
{
	const bool any = (netDialog && netDialog->isVisible()) || (securityDialog && securityDialog->isVisible()) ||
		(advancedDialog && advancedDialog->isVisible()) || (waitingDialog && waitingDialog->isVisible());
	if (!any)
		return;
	const Snapshot s = TakeSnapshot();
	if (netDialog && netDialog->isVisible())
		netDialog->refresh(s);
	if (securityDialog && securityDialog->isVisible())
		securityDialog->refresh(s);
	if (advancedDialog && advancedDialog->isVisible())
		advancedDialog->refresh(s);
	if (waitingDialog && waitingDialog->isVisible())
		waitingDialog->refresh(s);
}

void StartRefreshTimer(void)
{
	if (refreshTimer)
		return;
	refreshTimer = new QTimer(qApp);
	QObject::connect(refreshTimer, &QTimer::timeout, qApp, [] { RefreshAll(); });
	QObject::connect(qApp, &QCoreApplication::aboutToQuit, [] { appClosing = true; });
	refreshTimer->start(250);
}

QWidget *Owner(QWidget *parent)
{
	return parent ? parent : (QWidget *)consoleWindow;
}
}

void FkQtOpenNetplayDialog(QWidget *parent)
{
	if (!netDialog)
		netDialog = new NetplayDialog(Owner(parent));
	StartRefreshTimer();
	netDialog->showFront();
	RefreshAll();
}

void FkQtOpenNetplayLink(QWidget *parent, const std::string &link)
{
	std::string address, error;
	Transport transport;
	if (!ParseJoinLink(link, address, transport, error))
	{
		QMessageBox::warning(Owner(parent), QObject::tr("Network Play"), Q(error));
		return;
	}
	FkQtOpenNetplayDialog(parent);
	NetplayDialog *d = netDialog;
	if (!d)
		return;
	if (FkQtNetActive())
	{
		d->status->setText(QObject::tr("Leave the current session before joining %1.").arg(Q(address)));
		return;
	}
	d->joinRadio->setChecked(true);
	d->address->setText(Q(address));
	d->protocol->setCurrentIndex(transport == Transport::Udp ? 1 : 0);
	d->showDelay(FkQtNetGetOptions().guestDelay);
	RefreshAll();
	d->status->setText(QObject::tr("Press Connect to join %1 (%2).").arg(Q(address),
		transport == Transport::Udp ? QStringLiteral("UDP") : QStringLiteral("TCP")));
}

void FkQtOpenNetplayEncryptionDialog(QWidget *parent)
{
	if (!securityDialog)
		securityDialog = new SecurityDialog(Owner(parent));
	StartRefreshTimer();
	securityDialog->showFront();
	RefreshAll();
}

void FkQtOpenNetplayAdvancedDialog(QWidget *parent)
{
	if (!advancedDialog)
		advancedDialog = new AdvancedDialog(Owner(parent));
	StartRefreshTimer();
	advancedDialog->showFront();
	RefreshAll();
}

void FkQtOpenWaitingGamesDialog(QWidget *parent)
{
	if (!waitingDialog)
		waitingDialog = new WaitingDialog(Owner(parent));
	StartRefreshTimer();
	waitingDialog->showFront();
	RefreshAll();
}

void FkQtNetUpdateSnapshot(bool force)
{
	static std::chrono::steady_clock::time_point next;
	const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
	if (!force && now < next)
		return;
	next = now + std::chrono::milliseconds(100);
	Snapshot s;
	s.active = FK_NetActive();
	s.inGame = FK_NetInGame();
	s.host = FK_NetIsHost();
	if (s.active)
	{
		s.lobby = FK_NetLobby();
		s.status = FK_NetStatusText();
	}
	std::lock_guard<std::mutex> lock(snapshotLock);
	snapshot = s;
}

void FkQtNetDialogEvent(int kind, const std::string &text)
{
	NetplayDialog *d = netDialog;
	switch ((FK_NetEventKind)kind)
	{
	case FK_NET_EVENT_LOBBY:
		break;
	case FK_NET_EVENT_CHAT:
		if (d)
			d->appendChat(Q(text));
		break;
	case FK_NET_EVENT_STATUS:
		if (d)
		{
			d->appendChat("* " + Q(text));
			d->status->setText(Q(text));
		}
		break;
	case FK_NET_EVENT_TRUST:
	{
		if (trustOpen)
			break;
		trustOpen = true;
		const QString prompt = QObject::tr("The host's custom certificate could not be verified. Continue for this session?\n\n"
			"Certificate fingerprint\n%1").arg(Q(text));
		QMessageBox box(QMessageBox::Warning, QObject::tr("Network Play"), prompt, QMessageBox::Yes | QMessageBox::No,
			d ? (QWidget *)d : (QWidget *)consoleWindow);
		box.setObjectName("fkNetTrust");
		box.button(QMessageBox::Yes)->setObjectName("fkNetTrustYes");
		box.button(QMessageBox::No)->setObjectName("fkNetTrustNo");
		box.setDefaultButton(QMessageBox::No);
		const bool yes = box.exec() == QMessageBox::Yes;
		trustOpen = false;
		FCEU_WRAPPER_SCOPED_LOCK();
		if (FK_NetSession())
			FK_NetSession()->ConfirmFingerprint(yes);
		break;
	}
	case FK_NET_EVENT_STARTED:
		if (d)
			d->appendChat(QObject::tr("* The game started."));
		// Keyboard input goes to the game window.
		if (consoleWindow)
		{
			consoleWindow->raise();
			consoleWindow->activateWindow();
		}
		break;
	case FK_NET_EVENT_ENDED:
		if (d)
		{
			d->appendChat("* " + Q(text));
			d->status->setText(Q(text));
		}
		break;
	}
	RefreshAll();
}

// ---- UI test driver --------------------------------------------------------------------------------
// FCEUXK_NETUI_SCRIPT=<file>, one command per line ("#" comments), run from a GUI timer:
//   menu network|encryption|waiting|disconnect|advanced|matterbridge|automovies|chat
//                          trigger the Netplay menu action (modal dialogs open after the command)
//   type <text>            key presses with this text to the console window (the >_ prompt)
//   key Return|Escape      one key press and release to the console window
//   set <name> <value>     line edit text, combo box item text, check box / radio button 0|1
//   select <name> <row>    list or combo box row
//   click <name>           click a button (also check boxes and radio buttons)
//   enter <name>           Return in a line edit
//   wait <name> <seconds> [<regex>]   until the widget is visible (and its text matches)
//   log <name>             writes "TEXT <name> <enabled> <text>"
//   shot <name|main> <file.png>
//   sleep <ms>
//   quit                   close the main window (FCEUXK exits)
// FCEUXK_NETUI_LOG=<file> receives "OK <command>", "FAIL <command>: <reason>", TEXT lines, DONE.
namespace
{
struct UiTest
{
	QStringList lines;
	int pc = 0;
	FILE *log = nullptr;
	qint64 waitUntil = 0;
	QTimer *timer = nullptr;
	QElapsedTimer clock;
};
UiTest *uiTest = nullptr;

QWidget *FindWidget(const QString &name)
{
	if (name == "main")
		return consoleWindow;
	QWidget *hidden = nullptr;
	const QList<QWidget *> all = QApplication::allWidgets();
	for (QWidget *w : all)
	{
		if (w->objectName() != name)
			continue;
		if (w->isVisible())
			return w;
		hidden = w;
	}
	return hidden;
}

QString WidgetText(QWidget *w)
{
	if (QLabel *l = qobject_cast<QLabel *>(w))
		return l->text();
	if (QLineEdit *e = qobject_cast<QLineEdit *>(w))
		return e->text();
	if (QPlainTextEdit *p = qobject_cast<QPlainTextEdit *>(w))
		return p->toPlainText();
	if (QComboBox *c = qobject_cast<QComboBox *>(w))
		return c->currentText();
	if (QAbstractButton *b = qobject_cast<QAbstractButton *>(w))
		return b->text() + (b->isCheckable() ? (b->isChecked() ? " [x]" : " [ ]") : QString());
	if (QListWidget *list = qobject_cast<QListWidget *>(w))
	{
		QStringList rows;
		for (int i = 0; i < list->count(); i++)
			rows.append(list->item(i)->text());
		return rows.join('\n');
	}
	return w->windowTitle();
}

void UiLog(const QString &line)
{
	if (!uiTest || !uiTest->log)
		return;
	fprintf(uiTest->log, "%s\n", line.toUtf8().constData());
	fflush(uiTest->log);
}

// Runs one command. False: not finished yet (sleep, wait), call again.
bool UiCommand(const QString &line)
{
	const QStringList parts = line.split(' ', Qt::SkipEmptyParts);
	if (parts.isEmpty() || parts[0].startsWith('#'))
		return true;
	const QString cmd = parts[0];
	const QString name = parts.size() > 1 ? parts[1] : QString();
	const QString rest = line.section(' ', 2).trimmed();
	const qint64 now = uiTest->clock.elapsed();
	if (cmd == "sleep")
	{
		if (!uiTest->waitUntil)
		{
			uiTest->waitUntil = now + name.toInt();
			return false;
		}
		if (now < uiTest->waitUntil)
			return false;
		uiTest->waitUntil = 0;
		return true;
	}
	if (cmd == "wait")
	{
		const int seconds = parts.size() > 2 ? parts[2].toInt() : 30;
		const QString pattern = line.section(' ', 3).trimmed();
		if (!uiTest->waitUntil)
			uiTest->waitUntil = now + seconds * 1000;
		QWidget *w = FindWidget(name);
		const bool visible = w && w->isVisible();
		const bool match = visible && (pattern.isEmpty() || QRegularExpression(pattern).match(WidgetText(w)).hasMatch());
		if (match)
		{
			uiTest->waitUntil = 0;
			UiLog("OK " + line);
			return true;
		}
		if (now < uiTest->waitUntil)
			return false;
		uiTest->waitUntil = 0;
		UiLog("FAIL " + line + ": timeout, text: " + (w ? WidgetText(w).replace('\n', " | ") : QString("(no widget)")));
		return true;
	}
	if (cmd == "menu")
	{
		FkQtNetplayItem item = FKQT_NETPLAY_ITEM_COUNT;
		if (name == "network") item = FKQT_NETWORK_PLAY;
		else if (name == "encryption") item = FKQT_ENCRYPTION;
		else if (name == "waiting") item = FKQT_WAITING_GAMES;
		else if (name == "disconnect") item = FKQT_DISCONNECT;
		else if (name == "matterbridge") item = FKQT_MATTERBRIDGE;
		else if (name == "automovies") item = FKQT_AUTO_MOVIES;
		else if (name == "chat") item = FKQT_SEND_CHAT;
		else if (name == "advanced")
		{
			FkQtOpenNetplayAdvancedDialog(consoleWindow);
			UiLog("OK " + line);
			return true;
		}
		FkQtNetplayUpdateActions();
		QAction *act = FkQtNetplayAction(item);
		if (!act || !act->isEnabled())
		{
			UiLog("FAIL " + line + ": menu item missing or disabled");
			return true;
		}
		// Modal dialogs run their own event loop: open them after this command so the script
		// timer does not run the same command again from inside that loop.
		if (item == FKQT_MATTERBRIDGE || item == FKQT_AUTO_MOVIES)
			QTimer::singleShot(0, act, &QAction::trigger);
		else
			act->trigger();
		UiLog("OK " + line);
		return true;
	}
	if (cmd == "type" || cmd == "key")
	{
		if (!consoleWindow)
		{
			UiLog("FAIL " + line + ": no console window");
			return true;
		}
		if (cmd == "type")
		{
			const QString text = line.section(' ', 1);
			for (int i = 0; i < text.size(); i++)
				QCoreApplication::postEvent(consoleWindow, new QKeyEvent(QEvent::KeyPress, 0, Qt::NoModifier, QString(text[i])));
		}
		else
		{
			const int key = name == "Return" ? Qt::Key_Return : name == "Escape" ? Qt::Key_Escape : 0;
			if (!key)
			{
				UiLog("FAIL " + line + ": unknown key");
				return true;
			}
			QCoreApplication::postEvent(consoleWindow, new QKeyEvent(QEvent::KeyPress, key, Qt::NoModifier));
			QCoreApplication::postEvent(consoleWindow, new QKeyEvent(QEvent::KeyRelease, key, Qt::NoModifier));
		}
		UiLog("OK " + line);
		return true;
	}
	if (cmd == "quit")
	{
		UiLog("DONE");
		if (consoleWindow)
			consoleWindow->close();
		return true;
	}
	QWidget *w = FindWidget(name);
	if (!w)
	{
		UiLog("FAIL " + line + ": no widget " + name);
		return true;
	}
	if (cmd == "log")
	{
		UiLog("TEXT " + name + " " + (w->isEnabled() ? "1 " : "0 ") + WidgetText(w).replace('\n', " | "));
		return true;
	}
	if (cmd == "shot")
	{
		const bool ok = w->window()->grab().save(rest);
		UiLog((ok ? "OK " : "FAIL ") + line);
		return true;
	}
	if (cmd == "click")
	{
		QAbstractButton *b = qobject_cast<QAbstractButton *>(w);
		if (!b || !b->isEnabled())
		{
			UiLog("FAIL " + line + ": not an enabled button");
			return true;
		}
		b->click();
		UiLog("OK " + line);
		return true;
	}
	if (cmd == "enter")
	{
		QLineEdit *e = qobject_cast<QLineEdit *>(w);
		if (!e)
		{
			UiLog("FAIL " + line + ": not a line edit");
			return true;
		}
		emit e->returnPressed();
		UiLog("OK " + line);
		return true;
	}
	if (cmd == "select")
	{
		bool ok = false;
		const int row = rest.toInt();
		if (QListWidget *list = qobject_cast<QListWidget *>(w))
		{
			ok = row >= 0 && row < list->count();
			if (ok)
				list->setCurrentRow(row);
		}
		else if (QComboBox *c = qobject_cast<QComboBox *>(w))
		{
			ok = row >= 0 && row < c->count();
			if (ok)
				c->setCurrentIndex(row);
		}
		UiLog((ok ? "OK " : "FAIL ") + line);
		return true;
	}
	if (cmd == "set")
	{
		bool ok = true;
		if (QLineEdit *e = qobject_cast<QLineEdit *>(w))
		{
			e->setText(rest);
			emit e->editingFinished();
		}
		else if (QComboBox *c = qobject_cast<QComboBox *>(w))
		{
			const int index = c->findText(rest);
			ok = index >= 0;
			if (ok)
				c->setCurrentIndex(index);
		}
		else if (QAbstractButton *b = qobject_cast<QAbstractButton *>(w))
			b->setChecked(rest == "1");
		else
			ok = false;
		UiLog((ok ? "OK " : "FAIL ") + line);
		return true;
	}
	UiLog("FAIL " + line + ": unknown command");
	return true;
}

void UiTick(void)
{
	if (!uiTest)
		return;
	for (int guard = 0; guard < 50 && uiTest->pc < uiTest->lines.size(); guard++)
	{
		if (!UiCommand(uiTest->lines[uiTest->pc].trimmed()))
			return;
		uiTest->pc++;
	}
	if (uiTest->pc >= uiTest->lines.size() && uiTest->timer)
	{
		uiTest->timer->stop();
		UiLog("END");
	}
}
}

void FkQtNetUiTestInit(consoleWin_t *win)
{
	const char *script = getenv("FCEUXK_NETUI_SCRIPT");
	if (!script || !*script || uiTest)
		return;
	QFile file(QString::fromLocal8Bit(script));
	if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
		return;
	uiTest = new UiTest();
	uiTest->lines = QString::fromUtf8(file.readAll()).split('\n');
	const char *log = getenv("FCEUXK_NETUI_LOG");
	if (log && *log)
		uiTest->log = fopen(log, "w");
	uiTest->clock.start();
	uiTest->timer = new QTimer(win);
	QObject::connect(uiTest->timer, &QTimer::timeout, win, [] { UiTick(); });
	uiTest->timer->start(100);
}
