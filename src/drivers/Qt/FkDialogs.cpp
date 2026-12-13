// FCEUXK Qt dialogs: Matterbridge, Automatic Movies and Chat.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// Ported from the Snes9x++ Matterbridge and automatic movie dialogs (same author) and laid out
// like the FCEUXK Win32 dialogs (drivers/win/fk_core.rc).

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include "Qt/FkDialogs.h"
#include "Qt/FkCore.h"
#include "Qt/fceuWrapper.h"

#include "../../driver.h"
#include "../../file.h"
#include "../../fceuxk/automovie.h"
#include "../../fceuxk/chat.h"
#include "../../fceuxk/matterbridge.h"

namespace
{
QString Q(const std::string &s)
{
	return QString::fromUtf8(s.data(), (int)s.size());
}

std::string U(const QString &s)
{
	return std::string(s.toUtf8().constData());
}

QString ModeText(void)
{
	if (!FK_MatterbridgeSupported())
		return QObject::tr("Not available in this build (libcurl was not found).");
	switch (FK_MatterbridgeCurrentMode())
	{
	case FK_MATTERBRIDGE_OFFLINE: return QObject::tr("Mode: offline play.");
	case FK_MATTERBRIDGE_HOST: return QObject::tr("Mode: native netplay host (relays every player's chat).");
	default: return QObject::tr("Not used in this game (Kaillera or native netplay guest).");
	}
}

void BrowseFolder(QWidget *parent, QLineEdit *edit, const QString &title)
{
	const QString dir = QFileDialog::getExistingDirectory(parent, title, edit->text());
	if (!dir.isEmpty())
		edit->setText(QDir::toNativeSeparators(dir));
}
}

void FkQtOpenMatterbridgeDialog(QWidget *parent)
{
	QDialog dialog(parent);
	dialog.setObjectName("fkMatterbridgeDialog");
	dialog.setWindowTitle(QObject::tr("Matterbridge"));
	QVBoxLayout *layout = new QVBoxLayout(&dialog);

	QLabel *intro = new QLabel(QObject::tr(
		"Relays chat through the Matterbridge API (\"api\" gateway in matterbridge.toml). "
		"Used offline and when hosting native netplay."));
	intro->setWordWrap(true);
	layout->addWidget(intro);

	QFormLayout *form = new QFormLayout();
	QLineEdit *url = new QLineEdit();
	QLineEdit *gateway = new QLineEdit();
	QLineEdit *token = new QLineEdit();
	url->setMaxLength(500);
	gateway->setMaxLength(120);
	token->setMaxLength(250);
	token->setEchoMode(QLineEdit::Password);
	url->setObjectName("fkMbUrl");
	gateway->setObjectName("fkMbGateway");
	token->setObjectName("fkMbToken");
	token->setToolTip(QObject::tr("Optional API token. It is kept in memory only and never saved."));
	form->addRow(QObject::tr("API URL:"), url);
	form->addRow(QObject::tr("Gateway:"), gateway);
	form->addRow(QObject::tr("Token:"), token);
	layout->addLayout(form);

	QCheckBox *enable = new QCheckBox(QObject::tr("Enable Matterbridge"));
	enable->setObjectName("fkMbEnable");
	layout->addWidget(enable);
	QLabel *mode = new QLabel();
	QLabel *status = new QLabel();
	mode->setWordWrap(true);
	status->setWordWrap(true);
	mode->setObjectName("fkMbMode");
	status->setObjectName("fkMbStatus");
	layout->addWidget(mode);
	layout->addWidget(status);

	QDialogButtonBox *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Apply | QDialogButtonBox::Cancel);
	layout->addWidget(buttons);
	// Names for the UI test script (FCEUXK_NETUI_SCRIPT).
	buttons->button(QDialogButtonBox::Ok)->setObjectName("fkMbOk");
	buttons->button(QDialogButtonBox::Apply)->setObjectName("fkMbApply");
	buttons->button(QDialogButtonBox::Cancel)->setObjectName("fkMbCancel");

	{
		FCEU_WRAPPER_SCOPED_LOCK();
		const FK_MatterbridgeConfig cfg = FK_MatterbridgeGetConfig();
		url->setText(Q(cfg.url));
		gateway->setText(Q(cfg.gateway));
		token->setText(Q(cfg.token));
		enable->setChecked(FK_MatterbridgeIsEnabledByUser());
		enable->setEnabled(FK_MatterbridgeSupported());
	}
	auto refresh = [&] {
		FCEU_WRAPPER_SCOPED_LOCK();
		mode->setText(ModeText());
		status->setText(Q(FK_MatterbridgeStatus()));
	};
	refresh();
	QTimer timer;
	QObject::connect(&timer, &QTimer::timeout, &dialog, refresh);
	timer.start(250);

	auto apply = [&]() -> bool {
		FK_MatterbridgeConfig cfg;
		cfg.url = U(url->text().trimmed());
		cfg.gateway = U(gateway->text().trimmed());
		cfg.token = U(token->text().trimmed());
		bool ok;
		{
			FCEU_WRAPPER_SCOPED_LOCK();
			ok = FK_MatterbridgeSetup(cfg, enable->isChecked());
		}
		if (!ok)
		{
			QMessageBox::warning(&dialog, QObject::tr("Matterbridge"),
				QObject::tr("Enter an HTTP or HTTPS API URL and a gateway name. The optional token must contain no spaces."));
			return false;
		}
		if (g_config)
			g_config->save();
		refresh();
		return true;
	};
	QObject::connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked, &dialog, [&] { apply(); });
	QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] { if (apply()) dialog.accept(); });
	QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	dialog.exec();
}

void FkQtOpenAutoMoviesDialog(QWidget *parent)
{
	QDialog dialog(parent);
	dialog.setWindowTitle(QObject::tr("Automatic Movies and Chat"));
	QVBoxLayout *layout = new QVBoxLayout(&dialog);

	QGroupBox *movies = new QGroupBox(QObject::tr("Record a movie automatically"));
	QVBoxLayout *mv = new QVBoxLayout(movies);
	QCheckBox *offline = new QCheckBox(QObject::tr("Offline games"));
	QCheckBox *native = new QCheckBox(QObject::tr("Native netplay games"));
	QCheckBox *kaillera = new QCheckBox(QObject::tr("Kaillera games"));
	mv->addWidget(offline);
	mv->addWidget(native);
	mv->addWidget(kaillera);
	QHBoxLayout *dirRow = new QHBoxLayout();
	QLineEdit *movieDir = new QLineEdit();
	movieDir->setPlaceholderText(QObject::tr("FCEUX movie folder"));
	QPushButton *movieBrowse = new QPushButton(QObject::tr("Browse..."));
	dirRow->addWidget(new QLabel(QObject::tr("Folder:")));
	dirRow->addWidget(movieDir, 1);
	dirRow->addWidget(movieBrowse);
	mv->addLayout(dirRow);
	QLabel *movieInfo = new QLabel();
	movieInfo->setWordWrap(true);
	mv->addWidget(movieInfo);
	layout->addWidget(movies);

	QGroupBox *chat = new QGroupBox(QObject::tr("Chat"));
	QVBoxLayout *cv = new QVBoxLayout(chat);
	QCheckBox *recordChat = new QCheckBox(QObject::tr("Record chat in the movie (as subtitles)"));
	QCheckBox *showChat = new QCheckBox(QObject::tr("Show live chat on screen"));
	QCheckBox *chatWindow = new QCheckBox(QObject::tr("Open the chat window automatically during netplay"));
	showChat->setObjectName("fkShowChat");
	chatWindow->setObjectName("fkChatWindowAuto");
	cv->addWidget(recordChat);
	cv->addWidget(showChat);
	cv->addWidget(chatWindow);
	layout->addWidget(chat);

	QGroupBox *roms = new QGroupBox(QObject::tr("ROM folder (Kaillera game list and netplay)"));
	QHBoxLayout *rv = new QHBoxLayout(roms);
	QLineEdit *romDir = new QLineEdit();
	romDir->setPlaceholderText(QString::fromUtf8(FkQtDefaultRomFolder().c_str()));
	QPushButton *romBrowse = new QPushButton(QObject::tr("Browse..."));
	rv->addWidget(romDir, 1);
	rv->addWidget(romBrowse);
	layout->addWidget(roms);

	QDialogButtonBox *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
	layout->addWidget(buttons);

	{
		FCEU_WRAPPER_SCOPED_LOCK();
		offline->setChecked(FK_AutoMovieGetEnabled(FK_AUTOMOVIE_OFFLINE));
		native->setChecked(FK_AutoMovieGetEnabled(FK_AUTOMOVIE_NATIVE));
		kaillera->setChecked(FK_AutoMovieGetEnabled(FK_AUTOMOVIE_KAILLERA));
		recordChat->setChecked(FK_ChatGetRecordToMovie());
		showChat->setChecked(FK_ChatGetShowOnScreen());
		chatWindow->setChecked(FK_ChatGetAutoOpenWindow());
		movieDir->setText(Q(FK_AutoMovieGetDirectory()));
		movieInfo->setText(QObject::tr("Empty: FCEUX's movie folder (%1).")
			.arg(QDir::toNativeSeparators(Q(FCEU_GetPath(FCEUMKF_MOVIE)))));
	}
	romDir->setText(Q(FkQtRomFolderSetting()));

	QObject::connect(movieBrowse, &QPushButton::clicked, &dialog, [&] {
		BrowseFolder(&dialog, movieDir, QObject::tr("Folder for automatic movies"));
	});
	QObject::connect(romBrowse, &QPushButton::clicked, &dialog, [&] {
		BrowseFolder(&dialog, romDir, QObject::tr("ROM folder for the Kaillera game list and netplay"));
	});
	QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
		{
			FCEU_WRAPPER_SCOPED_LOCK();
			FK_AutoMovieSetEnabled(FK_AUTOMOVIE_OFFLINE, offline->isChecked());
			FK_AutoMovieSetEnabled(FK_AUTOMOVIE_NATIVE, native->isChecked());
			FK_AutoMovieSetEnabled(FK_AUTOMOVIE_KAILLERA, kaillera->isChecked());
			FK_AutoMovieSetDirectory(U(QDir::fromNativeSeparators(movieDir->text().trimmed())));
			FK_ChatSetRecordToMovie(recordChat->isChecked());
			FK_ChatSetShowOnScreen(showChat->isChecked());
			FK_ChatSetAutoOpenWindow(chatWindow->isChecked());
		}
		FkQtSetRomFolderSetting(U(QDir::fromNativeSeparators(romDir->text().trimmed())));
		if (g_config)
			g_config->save();
		dialog.accept();
	});
	QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	dialog.exec();
}

#ifndef FCEUXK_NATIVE_KAILLERA
// Builds without the native Kaillera client (see src/CMakeLists.txt).
bool FkQtKailleraAvailable(void) { return false; }
void FkQtOpenKailleraDialog(QWidget *) {}
#endif
