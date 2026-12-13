// FCEUXK Qt Kaillera dialog for the native n02 client.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// Ported from Snes9x++ qt/src/KailleraDialog.hpp (same author). Recordings (.krec) are not
// ported: FCEUXK records Kaillera games as automatic .fm2 movies.
//
// The backend (fceuxk/kaillera/native.h) is thread-safe and runs its own network thread, so the
// dialog polls it from a GUI timer without taking the emulator lock.

#ifdef FCEUXK_NATIVE_KAILLERA

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollBar>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include "Qt/FkKailleraDialog.h"
#include "Qt/FkKaillera.h"
#include "Qt/FkDialogs.h"
#include "Qt/FkCore.h"
#include "Qt/fceuWrapper.h"

#include "../../fceuxk/version.h"
#include "../../fceuxk/session.h"
#include "../../fceuxk/romcatalog.h"
#include "../../fceuxk/kaillera/native.h"
#include "../../fceuxk/kaillera/directory.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <set>
#include <thread>

namespace
{
typedef std::vector<std::pair<std::string, std::vector<std::string> > > Rows;

QString Q(const std::string &s) { return QString::fromUtf8(s.data(), (int)s.size()); }
std::string U(const QString &s) { return std::string(s.toUtf8().constData()); }

const char *SpeedName(int speed)
{
	static const char *const names[] = {"", "LAN", "Excellent", "Good", "Average", "Low", "Bad"};
	return speed >= 0 && speed <= 6 ? names[speed] : "";
}
const char *UserStatus(int status) { return status == 0 ? "Playing" : status == 2 ? "In a game" : "Idle"; }
std::string Number(int value) { return value < 0 ? std::string() : std::to_string(value); }
std::string Endpoint(const std::string &host, int port) { return host + ":" + std::to_string(port); }

// Sortable table whose rows carry a key (UserRole of column 0). Keeps the selection by key.
class Table : public QTableWidget
{
public:
	explicit Table(const QStringList &headers)
	{
		setColumnCount(headers.size());
		setHorizontalHeaderLabels(headers);
		horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
		horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
		horizontalHeader()->setMinimumSectionSize(52);
		for (int i = 1; i < headers.size(); ++i)
			setColumnWidth(i, headers[i] == QObject::tr("Address") ? 154 : 86);
		verticalHeader()->hide();
		verticalHeader()->setDefaultSectionSize(25);
		setAlternatingRowColors(true);
		setEditTriggers(NoEditTriggers);
		setSelectionMode(SingleSelection);
		setSelectionBehavior(SelectRows);
		setSortingEnabled(true);
	}

	std::string selection() const
	{
		QTableWidgetItem *cell = item(currentRow(), 0);
		return cell && cell->isSelected() ? U(cell->data(Qt::UserRole).toString()) : std::string();
	}

	void updateRows(const Rows &data)
	{
		if (rows == data)
			return;
		const std::string selected = selection();
		rows = data;
		setSortingEnabled(false);
		clearContents();
		setRowCount((int)rows.size());
		for (size_t row = 0; row < rows.size(); ++row)
		{
			for (size_t column = 0; column < rows[row].second.size(); ++column)
			{
				QTableWidgetItem *cell = new QTableWidgetItem;
				const QString label = Q(rows[row].second[column]);
				bool numeric = false;
				const int number = label.toInt(&numeric);
				cell->setData(Qt::DisplayRole, numeric ? QVariant(number) : QVariant(label));
				cell->setToolTip(label);
				cell->setData(Qt::UserRole, Q(rows[row].first));
				setItem((int)row, (int)column, cell);
			}
			if (!selected.empty() && rows[row].first == selected)
				selectRow((int)row);
		}
		setSortingEnabled(true);
	}

private:
	Rows rows;
};

QPushButton *Button(QHBoxLayout *bar, QObject *owner, const QString &title, const std::function<void()> &action)
{
	QPushButton *button = new QPushButton(title);
	button->setAutoDefault(false);
	bar->addWidget(button);
	QObject::connect(button, &QPushButton::clicked, owner, action);
	return button;
}

class Chat : public QWidget
{
public:
	explicit Chat(bool room)
	{
		QVBoxLayout *layout = new QVBoxLayout(this);
		layout->setContentsMargins(0, 0, 0, 0);
		transcript = new QPlainTextEdit;
		transcript->setReadOnly(true);
		layout->addWidget(transcript);
		QHBoxLayout *composer = new QHBoxLayout;
		layout->addLayout(composer);
		input = new QLineEdit;
		input->setMaxLength(240);
		input->setPlaceholderText(room ? QObject::tr("Message the room") : QObject::tr("Message the lobby"));
		composer->addWidget(input);
		auto send = [this, room] {
			const std::string text = U(input->text());
			if (!text.empty())
			{
				FK_KNSendChat(text, room);
				input->clear();
			}
		};
		sendButton = Button(composer, this, QObject::tr("Send"), send);
		connect(input, &QLineEdit::returnPressed, this, send);
	}

	void update(const std::vector<std::string> &lines, bool enabled)
	{
		input->setEnabled(enabled);
		sendButton->setEnabled(enabled);
		if (lines == shown)
			return;
		shown = lines;
		QStringList text;
		for (size_t i = 0; i < lines.size(); i++)
			text.append(Q(lines[i]));
		transcript->setPlainText(text.join('\n'));
		transcript->verticalScrollBar()->setValue(transcript->verticalScrollBar()->maximum());
	}

private:
	QPlainTextEdit *transcript;
	QLineEdit *input;
	QPushButton *sendButton;
	std::vector<std::string> shown;
};

// ---- game list and callbacks ------------------------------------------------------------------
FK_KailleraInfos handlers;          // from FkQtKailleraSetCallbacks
std::vector<std::string> gameTitles; // GUI thread
std::atomic<bool> scanning(false);
bool clientStarted = false;
std::function<void()> onGamesChanged;

// Until the Kaillera integration installs its callbacks, a game start is reported and ended so
// the other players are not left waiting for input.
int PlaceholderGame(char *game, int player, int players)
{
	const QString text = QObject::tr("Kaillera game \"%1\" started (player %2 of %3), but this build has no "
		"Kaillera game synchronization yet. The game was ended.").arg(QString::fromUtf8(game)).arg(player).arg(players);
	FK_KNEndGame();
	QMetaObject::invokeMethod(qApp, [text] {
		QMessageBox::information(nullptr, QObject::tr("Kaillera"), text);
	}, Qt::QueuedConnection);
	return 0;
}

// Kaillera lobby conventions (also in the Win32 n02 game list): rooms for chatting only.
const char *const kChatRooms[] = {"*Chat (not game)", "*Away (leave messages)"};

void ApplyInfos(void)
{
	std::string list;
	for (size_t i = 0; i < gameTitles.size(); i++)
	{
		list += gameTitles[i];
		list += '\0';
	}
	for (const char *room : kChatRooms)
	{
		list += room;
		list += '\0';
	}
	list += '\0';
	FK_KailleraInfos infos = handlers;
	infos.appName = FCEUXK_KAILLERA_APP_NAME;
	infos.gameList = list.c_str();
	if (!infos.gameCallback)
		infos.gameCallback = PlaceholderGame;
	FK_KNSetInfos(&infos);
}

void StartClient(void)
{
	if (clientStarted)
		return;
	clientStarted = FK_KNInit() == 0;
	if (clientStarted)
		QObject::connect(qApp, &QCoreApplication::aboutToQuit, [] { FK_KNShutdown(); });
	ApplyInfos();
}

// ---- server directory -------------------------------------------------------------------------
std::vector<std::string> ListingColumns(const FK_KNListing &e, bool games)
{
	const std::string address = Endpoint(e.host, e.port);
	if (games)
	{
		std::vector<std::string> c;
		c.push_back(e.name); c.push_back(e.emulator); c.push_back(e.owner); c.push_back(Number(e.ping));
		c.push_back(e.users); c.push_back(e.server); c.push_back(e.location); c.push_back(address);
		return c;
	}
	std::vector<std::string> c;
	c.push_back(e.name); c.push_back(e.location); c.push_back(Number(e.ping)); c.push_back(e.users);
	c.push_back(e.games); c.push_back(e.version); c.push_back(address);
	return c;
}

void BrowseDirectory(QWidget *parent, const std::function<bool(const FK_KNListing &)> &connectTo,
	const std::function<void(const FK_KNListing &)> &favorite)
{
	QDialog dialog(parent);
	dialog.setWindowTitle(QObject::tr("Kaillera Directory"));
	dialog.resize(870, 510);
	QVBoxLayout content(&dialog);
	QTabWidget tabs;
	content.addWidget(&tabs);
	Table servers(QStringList() << QObject::tr("Server") << QObject::tr("Location") << QObject::tr("Ping")
		<< QObject::tr("Users") << QObject::tr("Games") << QObject::tr("Version") << QObject::tr("Address"));
	Table games(QStringList() << QObject::tr("Game") << QObject::tr("Emulator") << QObject::tr("Owner")
		<< QObject::tr("Ping") << QObject::tr("Players") << QObject::tr("Server") << QObject::tr("Location") << QObject::tr("Address"));
	tabs.addTab(&servers, QObject::tr("Master Servers"));
	tabs.addTab(&games, QObject::tr("Waiting Games"));
	QHBoxLayout bar;
	content.addLayout(&bar);
	QLabel status;
	bar.addWidget(&status, 1);
	FK_KNDirectory entries[2];
	QString messages[2];
	bool requested[2] = {false, false};
	auto selected = [&]() -> FK_KNListing * {
		const int page = tabs.currentIndex();
		const std::string key = (page ? games : servers).selection();
		if (key.empty())
			return nullptr;
		const size_t index = (size_t)std::stoul(key);
		return index < entries[page].entries.size() ? &entries[page].entries[index] : nullptr;
	};
	auto render = [&](int page) {
		Rows rows;
		for (size_t i = 0; i < entries[page].entries.size(); ++i)
			rows.push_back(std::make_pair(std::to_string(i), ListingColumns(entries[page].entries[i], page == 1)));
		(page ? games : servers).updateRows(rows);
	};
	auto refresh = [&](int page) {
		requested[page] = true;
		FK_KNRequestDirectory(page == 1);
		status.setText(messages[page] = QObject::tr("Loading..."));
	};
	auto join = [&] {
		if (const FK_KNListing *entry = selected())
			if (connectTo(*entry))
				dialog.accept();
	};
	QPushButton *save = Button(&bar, &dialog, QObject::tr("Save Server"), [&] {
		if (const FK_KNListing *entry = selected())
			favorite(*entry);
	});
	QPushButton *ping = Button(&bar, &dialog, QObject::tr("Ping"), [&] {
		if (FK_KNListing *entry = selected())
		{
			entry->ping = FK_KNPing(entry->host, entry->port);
			render(tabs.currentIndex());
			if (entry->ping < 0)
				status.setText(QObject::tr("No ping reply"));
		}
	});
	Button(&bar, &dialog, QObject::tr("Refresh"), [&] { refresh(tabs.currentIndex()); });
	QPushButton *joinButton = Button(&bar, &dialog, QObject::tr("Connect"), join);
	Button(&bar, &dialog, QObject::tr("Close"), [&] { dialog.reject(); });
	QObject::connect(&tabs, &QTabWidget::currentChanged, &dialog, [&](int page) {
		if (page < 0)
			return;
		if (!requested[page])
			refresh(page);
		else
			status.setText(messages[page]);
	});
	QObject::connect(&games, &QTableWidget::cellActivated, &dialog, join);
	QObject::connect(&servers, &QTableWidget::cellActivated, &dialog, join);
	QTimer timer;
	QObject::connect(&timer, &QTimer::timeout, &dialog, [&] {
		for (int page = 0; page < 2; ++page)
		{
			if (FK_KNReadDirectory(page == 1, entries[page]))
			{
				messages[page] = entries[page].error.empty()
					? (page ? QObject::tr("%1 waiting games") : QObject::tr("%1 servers")).arg(entries[page].entries.size())
					: Q(entries[page].error);
				render(page);
				if (page == tabs.currentIndex())
					status.setText(messages[page]);
			}
		}
		const bool enabled = selected() != nullptr;
		save->setEnabled(enabled);
		ping->setEnabled(enabled);
		joinButton->setEnabled(enabled);
	});
	refresh(0);
	timer.start(100);
	dialog.exec();
	// Collect a download still running so the next browse can start a new one.
	for (int page = 0; page < 2; ++page)
	{
		FK_KNDirectory ignored;
		for (int i = 0; requested[page] && i < 100 && !FK_KNReadDirectory(page == 1, ignored); i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(70));
	}
}

// ---- main dialog ------------------------------------------------------------------------------
class KailleraDialog : public QDialog
{
public:
	explicit KailleraDialog(QWidget *parent) : QDialog(parent, Qt::Window)
	{
		setWindowTitle(tr("Kaillera"));
		resize(850, 585);
		config = FkQtBaseDirectory();
		addresses = FK_KNReadAddresses(config);

		QVBoxLayout *content = new QVBoxLayout(this);
		QHBoxLayout *profile = new QHBoxLayout;
		content->addLayout(profile);
		nick = new QLineEdit;
		nick->setMaxLength(31);
		nick->setMaximumWidth(200);
		nick->setText(Q(FkQtKailleraNickname()));
		if (nick->text().isEmpty())
			nick->setText(QStringLiteral("Player"));
		nick->setToolTip(tr("Saved when you connect. The first time: nick= from n02.ini (beside the program, then the ROM folder), "
			"else the netplay nickname. Used in the movie authors."));
		profile->addWidget(new QLabel(tr("Nickname")));
		profile->addWidget(nick);
		QCheckBox *stateBox = new QCheckBox(tr("Allow savestate transfers"));
		stateBox->setChecked(FkQtKailleraStateTransfer());
		stateBox->setToolTip(tr("Player 1 may load a savestate during the game; it is sent to everyone. "
			"Transfers happen only if every player allows them."));
		connect(stateBox, &QCheckBox::toggled, this, [](bool on) { FkQtKailleraSetStateTransfer(on); });
		profile->addWidget(stateBox);
		QCheckBox *batteryBox = new QCheckBox(tr("Send my battery save"));
		batteryBox->setChecked(FkQtKailleraSendBattery());
		batteryBox->setToolTip(tr("As player 1, send your battery save (.sav) at the start. "
			"Other players keep it in memory only."));
		connect(batteryBox, &QCheckBox::toggled, this, [](bool on) { FkQtKailleraSetSendBattery(on); });
		profile->addWidget(batteryBox);
		profile->addStretch();
		gamesLabel = new QLabel;
		profile->addWidget(gamesLabel);
		Button(profile, this, tr("Rescan ROMs"), [] { FkQtKailleraRefreshGameList(); });

		screen = new QStackedWidget;
		content->addWidget(screen);
		QWidget *setup = new QWidget, *connected = new QWidget;
		screen->addWidget(setup);
		screen->addWidget(connected);
		QVBoxLayout *setupLayout = new QVBoxLayout(setup), *connectedLayout = new QVBoxLayout(connected);
		setupLayout->setContentsMargins(0, 0, 0, 0);
		connectedLayout->setContentsMargins(0, 0, 0, 0);

		QHBoxLayout *footer = new QHBoxLayout;
		content->addLayout(footer);
		status = new QLabel;
		status->setWordWrap(true);
		footer->addWidget(status, 1);
		Button(footer, this, tr("Close"), [this] { hide(); });

		tabs = new QTabWidget;
		setupLayout->addWidget(tabs);
		QHBoxLayout *connectionBar = new QHBoxLayout;
		connectedLayout->addLayout(connectionBar);
		title = new QLabel;
		connectionBar->addWidget(title, 1);
		Button(connectionBar, this, tr("Disconnect"), [] { FK_KNDisconnect(); });
		sessions = new QTabWidget;
		connectedLayout->addWidget(sessions);

		buildServers();
		buildPeer();
		buildLobby();
		buildRoom();
		refreshAddresses();
		refreshGames();

		connect(&timer, &QTimer::timeout, this, [this] { refreshView(); });
		timer.start(100);
		refreshView();
	}

	void refreshGames(void)
	{
		gamesLabel->setText(scanning ? tr("Scanning the ROM folder...") : tr("%1 games in the ROM list").arg(gameTitles.size()));
		for (QComboBox *box : {newGameBox, peerGameBox})
		{
			const QString current = box->currentText();
			box->clear();
			for (size_t i = 0; i < gameTitles.size(); i++)
				box->addItem(Q(gameTitles[i]));
			if (box == newGameBox)
			{
				for (const char *room : kChatRooms)
					box->addItem(QString::fromLatin1(room));
			}
			const int index = box->findText(current);
			if (index >= 0)
				box->setCurrentIndex(index);
		}
	}

private:
	std::string config;
	std::vector<FK_KNAddress> addresses;
	QLineEdit *nick, *host, *peerHost;
	QSpinBox *port, *peerPort;
	QComboBox *speed, *newGameBox, *peerGameBox;
	QLabel *status, *title, *gamesLabel;
	QStackedWidget *screen;
	QTabWidget *tabs, *sessions;
	Table *saved, *peers, *users, *rooms, *players;
	Chat *lobbyChat, *roomChat;
	QPushButton *joinPeer, *hostPeer, *joinRoom, *newGame, *start, *leave, *kick;
	FK_KNView last;
	QTimer timer;

	std::string nickname(void) const
	{
		const std::string n = U(nick->text().trimmed());
		FkQtKailleraSetNickname(n);   // the name used for the next game (movie authors)
		return n;
	}
	void error(const QString &message) { QMessageBox::warning(this, tr("Kaillera"), message); }

	QVBoxLayout *page(QTabWidget *owner, const QString &name)
	{
		QWidget *w = new QWidget;
		QVBoxLayout *layout = new QVBoxLayout(w);
		owner->addTab(w, name);
		return layout;
	}

	void refreshAddresses(void)
	{
		Rows servers, storedPeers;
		for (size_t i = 0; i < addresses.size(); ++i)
		{
			std::vector<std::string> c;
			c.push_back(addresses[i].name);
			c.push_back(Endpoint(addresses[i].host, addresses[i].port));
			(addresses[i].peer ? storedPeers : servers).push_back(std::make_pair(std::to_string(i), c));
		}
		saved->updateRows(servers);
		peers->updateRows(storedPeers);
	}

	void saveAddress(const FK_KNAddress &entry)
	{
		if (entry.host.empty())
			return;
		bool replaced = false;
		for (size_t i = 0; i < addresses.size(); i++)
		{
			if (addresses[i].peer == entry.peer && addresses[i].host == entry.host && addresses[i].port == entry.port)
			{
				addresses[i] = entry;
				replaced = true;
			}
		}
		if (!replaced)
			addresses.push_back(entry);
		if (!FK_KNSaveAddresses(config, addresses))
			error(tr("Unable to save the addresses."));
		refreshAddresses();
	}

	void removeAddress(Table *table)
	{
		const std::string key = table->selection();
		if (key.empty())
			return;
		const size_t index = (size_t)std::stoul(key);
		if (index < addresses.size())
			addresses.erase(addresses.begin() + index);
		if (!FK_KNSaveAddresses(config, addresses))
			error(tr("Unable to save the addresses."));
		refreshAddresses();
	}

	std::string favoriteName(const std::string &h, int p, bool peer) const
	{
		for (size_t i = 0; i < addresses.size(); i++)
			if (addresses[i].peer == peer && addresses[i].host == h && addresses[i].port == p)
				return addresses[i].name;
		return std::string();
	}

	void startServer(void)
	{
		const std::string h = U(host->text().trimmed());
		if (!FK_KNConnect(h, port->value(), nickname(), speed->currentIndex() + 1, favoriteName(h, port->value(), false)))
			error(tr("Unable to connect. Check the server address, port and nickname."));
	}

	void startPeer(bool hosting)
	{
		const std::string address = U(peerHost->text().trimmed());
		if (!hosting && address.empty())
			return;
		if (!FK_KNOpenPeer(hosting ? std::string() : address, peerPort->value(), nickname(),
			hosting ? U(peerGameBox->currentText()) : std::string()))
			error(hosting ? tr("Choose a game from the ROM list and check the UDP port and nickname.")
				: tr("Check the peer address, port and nickname."));
	}

	void buildServers(void)
	{
		QVBoxLayout *layout = page(tabs, tr("&Servers"));
		QHBoxLayout *bar = new QHBoxLayout, *savedBar = new QHBoxLayout;
		host = new QLineEdit;
		host->setPlaceholderText(tr("Server address"));
		port = new QSpinBox;
		port->setRange(1, 65535);
		port->setValue(27888);
		speed = new QComboBox;
		for (int i = 1; i <= 6; ++i)
			speed->addItem(QString::fromLatin1(SpeedName(i)));
		speed->setToolTip(tr("Kaillera connection speed (frames per packet)"));
		bar->addWidget(host, 1);
		bar->addWidget(new QLabel(tr("Port")));
		bar->addWidget(port);
		bar->addWidget(speed);
		Button(bar, this, tr("Connect"), [this] { startServer(); });
		QPushButton *browse = Button(bar, this, tr("Browse Servers..."), [this] {
			BrowseDirectory(this, [this](const FK_KNListing &entry) {
				host->setText(Q(entry.host));
				port->setValue(entry.port);
				if (!FK_KNConnectToListing(entry, nickname(), speed->currentIndex() + 1))
				{
					error(entry.emulator.empty() ? tr("Unable to connect to the server.")
						: tr("This waiting game needs %1 and \"%2\" in your ROM list.").arg(Q(entry.emulator), Q(entry.name)));
					return false;
				}
				return true;
			}, [this](const FK_KNListing &entry) {
				FK_KNAddress a;
				a.name = entry.server.empty() ? entry.name : entry.server;
				a.host = entry.host;
				a.port = entry.port;
				saveAddress(a);
			});
		});
		if (!FK_KNDirectorySupported())
		{
			browse->setEnabled(false);
			browse->setToolTip(tr("This build has no libcurl: the Kaillera Reborn directory is not available."));
		}
		connect(host, &QLineEdit::returnPressed, this, [this] { startServer(); });
		layout->addLayout(bar);
		saved = new Table(QStringList() << tr("Favorite Server") << tr("Address"));
		layout->addWidget(saved);
		layout->addLayout(savedBar);
		Button(savedBar, this, tr("Save Address"), [this] {
			FK_KNAddress a;
			a.host = U(host->text().trimmed());
			a.name = a.host;
			a.port = port->value();
			saveAddress(a);
		});
		Button(savedBar, this, tr("Remove"), [this] { removeAddress(saved); });
		Button(savedBar, this, tr("Ping"), [this] {
			const int ms = FK_KNPing(U(host->text().trimmed()), port->value());
			status->setText(ms < 0 ? tr("No ping reply") : tr("%1 ms").arg(ms));
		});
		savedBar->addStretch();
		connect(saved, &QTableWidget::itemSelectionChanged, this, [this] { selectAddress(saved, host, port); });
		connect(saved, &QTableWidget::cellActivated, this, [this] { startServer(); });
	}

	void selectAddress(Table *table, QLineEdit *input, QSpinBox *number)
	{
		const std::string key = table->selection();
		if (key.empty())
			return;
		const size_t index = (size_t)std::stoul(key);
		if (index < addresses.size())
		{
			input->setText(Q(addresses[index].host));
			number->setValue(addresses[index].port);
		}
	}

	void buildPeer(void)
	{
		QVBoxLayout *layout = page(tabs, tr("&Peer-to-Peer"));
		QLabel *help = new QLabel(tr("The host shares their address and UDP port and picks the game; the guest connects. "
			"Both need the game in their ROM list and select Ready."));
		help->setWordWrap(true);
		layout->addWidget(help);
		QHBoxLayout *bar = new QHBoxLayout, *hostBar = new QHBoxLayout, *peersBar = new QHBoxLayout;
		peerHost = new QLineEdit;
		peerHost->setPlaceholderText(tr("Peer address"));
		peerPort = new QSpinBox;
		peerPort->setRange(1, 65535);
		peerPort->setValue(27886);
		bar->addWidget(peerHost, 1);
		bar->addWidget(new QLabel(tr("UDP port")));
		bar->addWidget(peerPort);
		joinPeer = Button(bar, this, tr("&Join"), [this] { startPeer(false); });
		layout->addLayout(bar);
		peerGameBox = new QComboBox;
		peerGameBox->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		peerGameBox->setMinimumContentsLength(30);
		hostBar->addWidget(new QLabel(tr("Game")));
		hostBar->addWidget(peerGameBox, 1);
		hostPeer = Button(hostBar, this, tr("&Host"), [this] { startPeer(true); });
		layout->addLayout(hostBar);
		connect(peerHost, &QLineEdit::returnPressed, this, [this] { startPeer(false); });
		peers = new Table(QStringList() << tr("Saved Peer") << tr("Address"));
		layout->addWidget(peers);
		layout->addLayout(peersBar);
		Button(peersBar, this, tr("Save Address"), [this] {
			FK_KNAddress a;
			a.host = U(peerHost->text().trimmed());
			a.name = a.host;
			a.port = peerPort->value();
			a.peer = true;
			saveAddress(a);
		});
		Button(peersBar, this, tr("Remove"), [this] { removeAddress(peers); });
		peersBar->addStretch();
		connect(peers, &QTableWidget::itemSelectionChanged, this, [this] { selectAddress(peers, peerHost, peerPort); });
		connect(peers, &QTableWidget::cellActivated, this, [this] { startPeer(false); });
	}

	void buildLobby(void)
	{
		QVBoxLayout *layout = page(sessions, tr("Lobby"));
		lobbyChat = new Chat(false);
		users = new Table(QStringList() << tr("Nickname") << tr("Ping") << tr("Speed") << tr("Status"));
		rooms = new Table(QStringList() << tr("Game") << tr("Emulator") << tr("Owner") << tr("Status") << tr("Players"));
		QSplitter *split = new QSplitter(Qt::Vertical), *top = new QSplitter(Qt::Horizontal);
		top->addWidget(lobbyChat);
		top->addWidget(users);
		top->setSizes(QList<int>() << 520 << 280);
		split->addWidget(top);
		split->addWidget(rooms);
		split->setSizes(QList<int>() << 260 << 180);
		layout->addWidget(split);
		QHBoxLayout *bar = new QHBoxLayout;
		layout->addLayout(bar);
		auto join = [this] {
			const std::string key = rooms->selection();
			if (!key.empty())
				FK_KNJoinRoom((unsigned int)std::stoul(key));
		};
		connect(rooms, &QTableWidget::cellActivated, this, join);
		joinRoom = Button(bar, this, tr("Join Game"), join);
		bar->addStretch();
		newGameBox = new QComboBox;
		newGameBox->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		newGameBox->setMinimumContentsLength(30);
		bar->addWidget(newGameBox);
		newGame = Button(bar, this, tr("New Game"), [this] {
			if (!FK_KNCreateRoom(U(newGameBox->currentText())))
				error(tr("Choose a game from the ROM list."));
		});
	}

	void buildRoom(void)
	{
		QVBoxLayout *layout = page(sessions, tr("Game Room"));
		roomChat = new Chat(true);
		players = new Table(QStringList() << tr("Nickname") << tr("Ping") << tr("Speed") << tr("Delay"));
		QSplitter *split = new QSplitter(Qt::Horizontal);
		split->addWidget(roomChat);
		split->addWidget(players);
		split->setSizes(QList<int>() << 520 << 280);
		layout->addWidget(split);
		QHBoxLayout *bar = new QHBoxLayout;
		layout->addLayout(bar);
		start = Button(bar, this, tr("Start Game"), [] { FK_KNStartGame(); });
		leave = Button(bar, this, tr("Leave Room"), [] { FK_KNLeaveRoom(); });
		kick = Button(bar, this, tr("Kick"), [this] {
			const std::string key = players->selection();
			if (!key.empty())
				FK_KNKick((unsigned short)std::stoul(key));
		});
		bar->addStretch();
	}

	void refreshView(void)
	{
		const FK_KNView view = FK_KNGetView();
		Rows roomRows, userRows, playerRows;
		const std::vector<FK_KNRoom> roomList = FK_KNRooms();
		for (size_t i = 0; i < roomList.size(); i++)
		{
			const FK_KNRoom &r = roomList[i];
			std::vector<std::string> c;
			c.push_back(r.name); c.push_back(r.emulator); c.push_back(r.owner);
			c.push_back(r.status == 1 ? "Playing" : r.status == 0 ? "Waiting" : "Not joinable"); c.push_back(r.players);
			roomRows.push_back(std::make_pair(std::to_string(r.id), c));
		}
		const std::vector<FK_KNUser> lobbyUsers = FK_KNUsers(false), roomUsers = FK_KNUsers(true);
		for (size_t i = 0; i < lobbyUsers.size(); i++)
		{
			const FK_KNUser &u = lobbyUsers[i];
			std::vector<std::string> c;
			c.push_back(u.name); c.push_back(Number(u.ping)); c.push_back(SpeedName(u.speed)); c.push_back(UserStatus(u.status));
			userRows.push_back(std::make_pair(std::to_string(u.id), c));
		}
		for (size_t i = 0; i < roomUsers.size(); i++)
		{
			const FK_KNUser &u = roomUsers[i];
			std::vector<std::string> c;
			c.push_back(u.name); c.push_back(Number(u.ping)); c.push_back(SpeedName(u.speed)); c.push_back(Number(view.frameDelay));
			playerRows.push_back(std::make_pair(std::to_string(u.id), c));
		}
		screen->setCurrentIndex(view.connected ? 1 : 0);
		sessions->setTabVisible(0, !view.peer);
		sessions->setTabVisible(1, view.inRoom || view.peer);
		if (view.peer || (view.inRoom && !last.inRoom))
			sessions->setCurrentIndex(1);
		else if (!view.inRoom)
			sessions->setCurrentIndex(0);
		title->setText(Q(view.address + (view.inRoom && !view.roomName.empty() ? "  /  " + view.roomName : "")));
		if (view.notice != last.notice || status->text().isEmpty())
			status->setText(Q(view.notice));
		lobbyChat->update(FK_KNLobbyChat(), view.loggedIn);
		roomChat->update(FK_KNRoomChat(), view.inRoom);
		rooms->updateRows(roomRows);
		users->updateRows(userRows);
		players->updateRows(playerRows);
		const bool haveGames = !gameTitles.empty();
		joinPeer->setEnabled(!view.connected);
		hostPeer->setEnabled(!view.connected && haveGames);
		joinRoom->setEnabled(view.loggedIn && !view.inRoom && !rooms->selection().empty());
		newGame->setEnabled(view.loggedIn && !view.inRoom && haveGames);
		start->setEnabled(view.inRoom && !view.playing && (view.peer || view.hosting));
		start->setText(view.peer ? (view.ready ? tr("Un&ready") : tr("&Ready")) : tr("&Start Game"));
		leave->setText(view.peer ? tr("Leave P2P") : tr("Leave Room"));
		kick->setVisible(!view.peer);
		kick->setEnabled(view.hosting && !view.playing && !players->selection().empty());
		last = view;
	}
};

QPointer<KailleraDialog> dialogInstance;
}

void FkQtKailleraSetCallbacks(const FK_KailleraInfos &callbacks)
{
	handlers = callbacks;
	handlers.appName = nullptr;
	handlers.gameList = nullptr;
	if (clientStarted)
		ApplyInfos();
}

void FkQtKailleraRefreshGameList(void)
{
	if (scanning.exchange(true))
		return;
	if (dialogInstance)
		dialogInstance->refreshGames();
	std::thread([] {
		FK_RomCatalogScan();
		QMetaObject::invokeMethod(qApp, [] {
			{
				// The loaded game is listed even if it is outside the ROM folder (as on Win32).
				FCEU_WRAPPER_SCOPED_LOCK();
				FK_RomCatalogAddLoaded();
			}
			const std::vector<FK_RomEntry> entries = FK_RomCatalogList();
			std::set<std::string> seen;
			std::vector<std::string> titles;
			for (size_t i = 0; i < entries.size(); i++)
			{
				const std::string t = entries[i].title.substr(0, 127);
				if (!t.empty() && seen.insert(t).second)
					titles.push_back(t);
			}
			gameTitles = titles;
			scanning = false;
			if (clientStarted)
				ApplyInfos();
			if (dialogInstance)
				dialogInstance->refreshGames();
		}, Qt::QueuedConnection);
	}).detach();
}

bool FkQtKailleraAvailable(void)
{
	return true;
}

void FkQtOpenKailleraDialog(QWidget *parent)
{
	StartClient();
	if (!dialogInstance)
	{
		dialogInstance = new KailleraDialog(parent);
		FkQtKailleraRefreshGameList();
	}
	dialogInstance->show();
	dialogInstance->raise();
	dialogInstance->activateWindow();
}

#endif // FCEUXK_NATIVE_KAILLERA
