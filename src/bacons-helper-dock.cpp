#ifdef BH_HAVE_LIBSECRET
// libsecret pulls in GLib/GDBus declarations with a member named `signals`.
// Include it before Qt so Qt keyword macros can never rewrite GLib headers.
#include <libsecret/secret.h>
#endif

#include "bacons-helper-dock.hpp"
#include "event-countdown-panel.hpp"
#include "language-panel.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <QAbstractItemView>
#include <QByteArray>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QFormLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QScrollArea>
#include <QSettings>
#include <QSpinBox>
#include <QSslSocket>
#include <QStringList>
#include <QSysInfo>
#include <QTabWidget>
#include <QTabBar>
#include <QFileDialog>
#include <QSaveFile>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QtNumeric>
#include <QUrl>
#include <QUrlQuery>
#include <QVBoxLayout>

#include <cstring>

#ifdef _WIN32
#include <windows.h>
#include <wincrypt.h>
#endif

namespace {
constexpr auto kDefaultServer = "https://baconshelper.com";

QString historyTimeText(const QString &value)
{
	QDateTime timestamp = QDateTime::fromString(value, Qt::ISODateWithMs);
	if (!timestamp.isValid())
		timestamp = QDateTime::fromString(value, Qt::ISODate);
	return timestamp.isValid()
		? timestamp.toLocalTime().toString(QStringLiteral("MMM d HH:mm:ss"))
		: QStringLiteral("—");
}

QString configPath()
{
	char *path = obs_module_config_path("bacons-helper.ini");
	if (!path)
		return {};
	const QString result = QString::fromUtf8(path);
	bfree(path);
	return result;
}

QString protectToken(const QString &token)
{
	if (token.isEmpty())
		return {};
#ifdef _WIN32
	const QByteArray input = token.toUtf8();
	DATA_BLOB source{};
	source.pbData = reinterpret_cast<BYTE *>(const_cast<char *>(input.constData()));
	source.cbData = static_cast<DWORD>(input.size());
	DATA_BLOB encrypted{};
	if (CryptProtectData(&source, L"Bacons Helper OBS credential", nullptr, nullptr,
					 nullptr, CRYPTPROTECT_UI_FORBIDDEN, &encrypted)) {
		const QByteArray bytes(reinterpret_cast<char *>(encrypted.pbData),
						  static_cast<int>(encrypted.cbData));
		LocalFree(encrypted.pbData);
		return QStringLiteral("dpapi:") + QString::fromLatin1(bytes.toBase64());
	}
#endif
	return {};
}

QString unprotectToken(const QString &stored)
{
	if (stored.startsWith(QStringLiteral("dpapi:"))) {
#ifdef _WIN32
		const QByteArray encrypted = QByteArray::fromBase64(stored.mid(6).toLatin1());
		DATA_BLOB source{};
		source.pbData = reinterpret_cast<BYTE *>(const_cast<char *>(encrypted.constData()));
		source.cbData = static_cast<DWORD>(encrypted.size());
		DATA_BLOB clear{};
		if (CryptUnprotectData(&source, nullptr, nullptr, nullptr, nullptr,
						 CRYPTPROTECT_UI_FORBIDDEN, &clear)) {
			const QString token = QString::fromUtf8(reinterpret_cast<char *>(clear.pbData),
										 static_cast<int>(clear.cbData));
			LocalFree(clear.pbData);
			return token;
		}
#endif
		return {};
	}
	return {};
}

#ifdef BH_HAVE_LIBSECRET
const SecretSchema kBaconsHelperSecretSchema = {
	"com.baconshelper.obs.credential",
	SECRET_SCHEMA_NONE,
	{
		{"application", SECRET_SCHEMA_ATTRIBUTE_STRING},
		{"server", SECRET_SCHEMA_ATTRIBUTE_STRING},
		{nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING},
	},
};

QString secretServiceLookup(const QString &server, QString *errorMessage)
{
	const QByteArray serverUtf8 = server.toUtf8();
	GError *error = nullptr;
	gchar *password = secret_password_lookup_sync(
		&kBaconsHelperSecretSchema, nullptr, &error,
		"application", "bacons-helper-obs",
		"server", serverUtf8.constData(),
		nullptr);

	if (error) {
		if (errorMessage)
			*errorMessage = QString::fromUtf8(error->message);
		g_error_free(error);
		return {};
	}
	if (!password)
		return {};

	const QString token = QString::fromUtf8(password);
	secret_password_free(password);
	return token;
}

bool secretServiceStore(const QString &server, const QString &token, QString *errorMessage)
{
	const QByteArray serverUtf8 = server.toUtf8();
	const QByteArray tokenUtf8 = token.toUtf8();
	GError *error = nullptr;
	const gboolean ok = secret_password_store_sync(
		&kBaconsHelperSecretSchema,
		SECRET_COLLECTION_DEFAULT,
		"Bacons Helper OBS credential",
		tokenUtf8.constData(),
		nullptr,
		&error,
		"application", "bacons-helper-obs",
		"server", serverUtf8.constData(),
		nullptr);

	if (!ok || error) {
		if (errorMessage)
			*errorMessage = error ? QString::fromUtf8(error->message)
								  : QStringLiteral("Secret Service rejected the credential.");
		if (error)
			g_error_free(error);
		return false;
	}
	return true;
}

bool secretServiceClear(const QString &server, QString *errorMessage)
{
	const QByteArray serverUtf8 = server.toUtf8();
	GError *error = nullptr;
	const gboolean ok = secret_password_clear_sync(
		&kBaconsHelperSecretSchema,
		nullptr,
		&error,
		"application", "bacons-helper-obs",
		"server", serverUtf8.constData(),
		nullptr);

	// A false return without GError only means that no matching secret was
	// present. That is already the desired state for a clear operation.
	if (error) {
		if (errorMessage)
			*errorMessage = QString::fromUtf8(error->message);
		g_error_free(error);
		return false;
	}
	Q_UNUSED(ok);
	return true;
}
#endif

QCheckBox *addToggle(QVBoxLayout *layout, const QString &label, const QString &key,
					 QMap<QString, QCheckBox *> &target)
{
	auto *toggle = new QCheckBox(label);
	toggle->setProperty("bhKey", key);
	layout->addWidget(toggle);
	target.insert(key, toggle);
	return toggle;
}
} // namespace

BaconsHelperDock::BaconsHelperDock(QWidget *parent) : QWidget(parent)
{
#ifdef _WIN32
	// Qt 6 implements TLS through runtime plugins. OBS already owns the Qt
	// runtime. Add this module's private Qt plugin tree before probing TLS so we
	// do not have to install or overwrite plugins in OBS's global Qt directory.
	char *qtPluginPath = obs_module_file("qt-plugins");
	if (qtPluginPath) {
		const QString pluginPath = QString::fromUtf8(qtPluginPath);
		QCoreApplication::addLibraryPath(pluginPath);
		blog(LOG_INFO, "[Bacons Helper] Added private Qt plugin path: %s", qtPluginPath);
		bfree(qtPluginPath);
	}

	// Prefer the native Windows Schannel plugin packaged alongside the
	// companion instead of depending on a separately installed OpenSSL.
	const auto tlsBackends = QSslSocket::availableBackends();
	const QString tlsBackendSummary = QStringList(tlsBackends).join(QStringLiteral(", "));
	blog(LOG_INFO, "[Bacons Helper] Qt TLS backends: %s",
		 tlsBackendSummary.isEmpty() ? "none" : tlsBackendSummary.toUtf8().constData());
	if (tlsBackends.contains(QStringLiteral("schannel"))) {
		if (QSslSocket::setActiveBackend(QStringLiteral("schannel"))) {
			blog(LOG_INFO, "[Bacons Helper] Using Qt Schannel TLS backend");
		} else {
			blog(LOG_WARNING, "[Bacons Helper] Qt reported Schannel but could not activate it");
		}
	}
#endif

	network_ = new QNetworkAccessManager(this);
	buildUi();
	loadLocalSettings();
	setControlsEnabled(!token_.isEmpty());
	if (!token_.isEmpty()) {
		refresh();
		if (commandHistorySelected_)
			refreshCommandHistory();
	} else if (!credentialStorageWarning_.isEmpty()) {
		setStatus(QStringLiteral("⚠ Not paired — secure credential storage is unavailable: %1")
				  .arg(credentialStorageWarning_), false);
	} else {
		setStatus(QStringLiteral("✕ Not paired — generate a code in the Bacons Helper dashboard."), false);
	}
}

void BaconsHelperDock::buildUi()
{
	auto *outer = new QVBoxLayout(this);
	outer->setContentsMargins(8, 8, 8, 8);

	status_ = new QLabel();
	status_->setWordWrap(true);
	channel_ = new QLabel(QStringLiteral("Channel: not paired"));
	outer->addWidget(status_);
	outer->addWidget(channel_);

	auto *tabs = new QTabWidget();
	tabs->setDocumentMode(true);
	tabs->setUsesScrollButtons(true);
	tabs->setElideMode(Qt::ElideRight);
	tabs->tabBar()->hide();
	auto *navigationSelector = new QComboBox();
	navigationSelector->setAccessibleName(QStringLiteral("Companion section"));
	outer->addWidget(navigationSelector);
	outer->addWidget(tabs, 1);

	auto *connection = new QWidget();
	auto *connectionLayout = new QFormLayout(connection);
	serverUrl_ = new QLineEdit(QString::fromLatin1(kDefaultServer));
	serverUrl_->setPlaceholderText(QString::fromLatin1(kDefaultServer));
	pairCode_ = new QLineEdit();
	pairCode_->setPlaceholderText(QStringLiteral("ABCD-EFGH"));
	pairCode_->setMaxLength(12);
	connectionLayout->addRow(QStringLiteral("Server"), serverUrl_);
	connectionLayout->addRow(QStringLiteral("Pairing code"), pairCode_);
	auto *connectionButtons = new QWidget();
	auto *connectionButtonsLayout = new QHBoxLayout(connectionButtons);
	connectionButtonsLayout->setContentsMargins(0, 0, 0, 0);
	pairButton_ = new QPushButton(QStringLiteral("Pair"));
	disconnectButton_ = new QPushButton(QStringLiteral("Disconnect & revoke"));
	refreshButton_ = new QPushButton(QStringLiteral("Refresh"));
	connectionButtonsLayout->addWidget(pairButton_);
	connectionButtonsLayout->addWidget(refreshButton_);
	connectionButtonsLayout->addWidget(disconnectButton_);
	connectionLayout->addRow(connectionButtons);
	auto *securityNote = new QLabel(QStringLiteral(
		"OBS receives a revocable Bacons Helper credential scoped to this channel. "
		"It never stores your Twitch OAuth token or Bacons Helper website session."));
	securityNote->setWordWrap(true);
	connectionLayout->addRow(securityNote);
	tabs->addTab(connection, QStringLiteral("Connection"));

	auto *channelTab = new QWidget();
	auto *channelLayout = new QVBoxLayout(channelTab);
	addToggle(channelLayout, QStringLiteral("Translator"), QStringLiteral("translator"), channelToggles_);
	addToggle(channelLayout, QStringLiteral("Follow-bot filter"), QStringLiteral("auto_bot_silencer"), channelToggles_);
	addToggle(channelLayout, QStringLiteral("Follow-bot removal notifications"), QStringLiteral("bot_removal_notifications"), channelToggles_);
	addToggle(channelLayout, QStringLiteral("Chat seeding"), QStringLiteral("chat_seeding"), channelToggles_);
	addToggle(channelLayout, QStringLiteral("Animal / spawnable events"), QStringLiteral("spawnables"), channelToggles_);
	addToggle(channelLayout, QStringLiteral("Bot muted"), QStringLiteral("bot_muted"), channelToggles_);
	addToggle(channelLayout, QStringLiteral("Chat notifications"), QStringLiteral("chat_notifications"), channelToggles_);
	addToggle(channelLayout, QStringLiteral("Automatic raid shoutout"), QStringLiteral("raid_shoutout"), channelToggles_);
	addToggle(channelLayout, QStringLiteral("Reduced messaging"), QStringLiteral("reduced_messaging"), channelToggles_);
	addToggle(channelLayout, QStringLiteral("Lurk command"), QStringLiteral("lurk_command"), channelToggles_);
	addToggle(channelLayout, QStringLiteral("Unlurk command"), QStringLiteral("unlurk_command"), channelToggles_);
	addToggle(channelLayout, QStringLiteral("Welcome messages"), QStringLiteral("welcome"), channelToggles_);
	addToggle(channelLayout, QStringLiteral("Walk-On messages"), QStringLiteral("walk_on_welcome"), channelToggles_);
	addToggle(channelLayout, QStringLiteral("Follower notifications"), QStringLiteral("follower_notifications"), channelToggles_);
	addToggle(channelLayout, QStringLiteral("Song notifications"), QStringLiteral("song_notification"), channelToggles_);
	channelLayout->addStretch();
	tabs->addTab(channelTab, QStringLiteral("Channel"));
	auto *languagePanel = new LanguagePanel(
		[this](const QString &path, const QJsonObject &payload) {
			const QString requestToken = token_;
			auto *reply = sendJson("POST", path, payload);
			connect(reply, &QNetworkReply::finished, this, [this, reply, requestToken] {
				if (token_ == requestToken) handleAuthFailure(reply);
			});
			return reply;
		}, [this] { return token_; }, configPath(), tabs);
	tabs->addTab(languagePanel, QStringLiteral("Translation"));

	auto *eventsTab = new QWidget();
	auto *eventsLayout = new QVBoxLayout(eventsTab);
	const QList<QPair<QString, QString>> events = {
		{QStringLiteral("follow"), QStringLiteral("Follows")},
		{QStringLiteral("subscription"), QStringLiteral("Subscriptions & resubs")},
		{QStringLiteral("gift_subscription"), QStringLiteral("Gift subscriptions")},
		{QStringLiteral("raid"), QStringLiteral("Raids")},
		{QStringLiteral("cheer"), QStringLiteral("Cheers & Bits")},
		{QStringLiteral("redemption"), QStringLiteral("Channel Point redemptions")},
		{QStringLiteral("donation"), QStringLiteral("Charity donations")},
		{QStringLiteral("shoutout"), QStringLiteral("Received shoutouts")},
		{QStringLiteral("auto_live"), QStringLiteral("Auto Live")},
		{QStringLiteral("walk_on"), QStringLiteral("Walk-On Messages")},
		{QStringLiteral("follow_bot_ad_removed"), QStringLiteral("Removed follow-bot ads")},
		{QStringLiteral("custom_mini_game_winner"), QStringLiteral("Custom Mini-Game winner")},
		{QStringLiteral("giveaway_winner"), QStringLiteral("Giveaway winner")},
	};
	for (const auto &event : events)
		addToggle(eventsLayout, event.second, event.first, eventToggles_);
	auto *testRow = new QHBoxLayout();
	testEventType_ = new QComboBox();
	const QList<QPair<QString, QString>> testEvents = {
		{QStringLiteral("follow"), QStringLiteral("Follow")},
		{QStringLiteral("subscription"), QStringLiteral("Subscription")},
		{QStringLiteral("gift_subscription"), QStringLiteral("Gift Subscription")},
		{QStringLiteral("raid"), QStringLiteral("Raid")},
		{QStringLiteral("cheer"), QStringLiteral("Cheer / Bits")},
		{QStringLiteral("donation"), QStringLiteral("Charity Donation")},
		{QStringLiteral("redemption"), QStringLiteral("Channel Point Redemption")},
		{QStringLiteral("auto_live"), QStringLiteral("Auto Live")},
		{QStringLiteral("walk_on"), QStringLiteral("Walk-On")},
		{QStringLiteral("follow_bot_ad_removed"), QStringLiteral("Removed Follow-Bot Ad")},
		{QStringLiteral("custom_mini_game_winner"), QStringLiteral("Mini-Game Winner")},
		{QStringLiteral("giveaway_winner"), QStringLiteral("Giveaway Winner")},
	};
	for (const auto &event : testEvents)
		testEventType_->addItem(event.second, event.first);
	testEventButton_ = new QPushButton(QStringLiteral("Send Test Event"));
	testRow->addWidget(testEventType_, 1);
	testRow->addWidget(testEventButton_);
	eventsLayout->addLayout(testRow);
	eventsLayout->addStretch();
	tabs->addTab(eventsTab, QStringLiteral("Stream Events"));

	auto *historyTab = new QWidget();
	auto *historyLayout = new QVBoxLayout(historyTab);
	auto *historyHelp = new QLabel(QStringLiteral(
		"Recent Bacons Helper activity for this channel. History is stored server-side so it remains available after OBS restarts."));
	historyHelp->setWordWrap(true);
	historyLayout->addWidget(historyHelp);
	auto *historyToolbar = new QHBoxLayout();
	historyFilter_ = new QComboBox();
	historyFilter_->addItem(QStringLiteral("All events"), QStringLiteral("all"));
	historyFilter_->addItem(QStringLiteral("Moderation"), QStringLiteral("moderation"));
	historyFilter_->addItem(QStringLiteral("Subscriptions"), QStringLiteral("subscriptions"));
	historyFilter_->addItem(QStringLiteral("Raids"), QStringLiteral("raids"));
	historyFilter_->addItem(QStringLiteral("Follows"), QStringLiteral("follows"));
	historyFilter_->addItem(QStringLiteral("Engagement"), QStringLiteral("engagement"));
	historyFilter_->addItem(QStringLiteral("Other"), QStringLiteral("other"));
	historySearch_ = new QLineEdit();
	historySearch_->setPlaceholderText(QStringLiteral("Search event history"));
	historySearch_->setClearButtonEnabled(true);
	historyRefreshButton_ = new QPushButton(QStringLiteral("Refresh History"));
	historyToolbar->addWidget(historyFilter_);
	historyToolbar->addWidget(historySearch_, 1);
	historyToolbar->addWidget(historyRefreshButton_);
	historyLayout->addLayout(historyToolbar);
	historyTree_ = new QTreeWidget();
	historyTree_->setColumnCount(4);
	historyTree_->setHeaderLabels({QStringLiteral("Time"), QStringLiteral("Event"), QStringLiteral("User"), QStringLiteral("Details")});
	historyTree_->setRootIsDecorated(false);
	historyTree_->setAlternatingRowColors(true);
	historyTree_->setUniformRowHeights(true);
	historyTree_->setSelectionMode(QAbstractItemView::SingleSelection);
	historyTree_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
	historyTree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
	historyTree_->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
	historyTree_->header()->setSectionResizeMode(3, QHeaderView::Stretch);
	historyStatus_ = new QLabel(QStringLiteral("Pair and refresh to load recent events."));
	historyStatus_->setWordWrap(true);
	historyLayout->addWidget(historyTree_, 1);
	historyLayout->addWidget(historyStatus_);
	auto *exportHistory = new QPushButton(QStringLiteral("Export visible history…"));
	historyLayout->addWidget(exportHistory);
	connect(exportHistory, &QPushButton::clicked, this, [this] {
		const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("Export visible event history"), QStringLiteral("bacons-helper-events.json"), QStringLiteral("JSON (*.json)"));
		if (path.isEmpty()) return;
		QJsonArray rows;
		for (int index = 0; index < historyTree_->topLevelItemCount(); ++index) {
			auto *item = historyTree_->topLevelItem(index);
			if (item->isHidden()) continue;
			rows.append(QJsonObject{{QStringLiteral("time"), item->text(0)}, {QStringLiteral("event"), item->text(1)}, {QStringLiteral("user"), item->text(2)}, {QStringLiteral("details"), item->text(3)}});
		}
		QSaveFile file(path);
		const QByteArray bytes = QJsonDocument(rows).toJson(QJsonDocument::Indented);
		const bool saved = file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
		historyStatus_->setText(saved ? QStringLiteral("Visible event history exported.") : QStringLiteral("Unable to save event history."));
	});
	tabs->addTab(historyTab, QStringLiteral("Event History"));

	auto *overlaysTab = new QWidget();
	auto *overlaysLayout = new QVBoxLayout(overlaysTab);
	auto *overlayTabs = new QTabWidget();
	overlaysLayout->addWidget(overlayTabs);

	const auto configureColorField = [](QLineEdit *field) {
		field->setMaxLength(7);
		field->setValidator(new QRegularExpressionValidator(
			QRegularExpression(QStringLiteral("^#[0-9A-Fa-f]{6}$")), field));
	};
	const auto configureSizeField = [](QSpinBox *field) {
		field->setRange(8, 256);
		field->setValue(64);
		field->setSuffix(QStringLiteral(" px"));
	};

	auto *winLossPane = new QWidget();
	auto *winLossForm = new QFormLayout(winLossPane);
	winLossColor_ = new QLineEdit(QStringLiteral("#AAAAAA"));
	configureColorField(winLossColor_);
	winLossSize_ = new QSpinBox();
	configureSizeField(winLossSize_);
	winLossGameTitle_ = new QCheckBox(QStringLiteral("Show game title"));
	winLossRatio_ = new QCheckBox(QStringLiteral("Show win/loss ratio"));
	winLossWinPercent_ = new QCheckBox(QStringLiteral("Show win percentage"));
	winLossLossPercent_ = new QCheckBox(QStringLiteral("Show loss percentage"));
	winLossLastGame_ = new QCheckBox(QStringLiteral("Show last game"));
	winLossForm->addRow(QStringLiteral("Color"), winLossColor_);
	winLossForm->addRow(QStringLiteral("Font size"), winLossSize_);
	winLossForm->addRow(winLossGameTitle_);
	winLossForm->addRow(winLossRatio_);
	winLossForm->addRow(winLossWinPercent_);
	winLossForm->addRow(winLossLossPercent_);
	winLossForm->addRow(winLossLastGame_);
	overlayTabs->addTab(winLossPane, QStringLiteral("Win / Loss"));

	auto *deathPane = new QWidget();
	auto *deathForm = new QFormLayout(deathPane);
	deathColor_ = new QLineEdit(QStringLiteral("#AAAAAA"));
	configureColorField(deathColor_);
	deathSize_ = new QSpinBox();
	configureSizeField(deathSize_);
	deathShowTitle_ = new QCheckBox(QStringLiteral("Show game title"));
	deathUseCustomText_ = new QCheckBox(QStringLiteral("Use custom text"));
	deathCustomText_ = new QLineEdit(QStringLiteral("💀 Deaths"));
	deathCustomText_->setMaxLength(100);
	deathCustomText_->setEnabled(false);
	deathForm->addRow(QStringLiteral("Color"), deathColor_);
	deathForm->addRow(QStringLiteral("Font size"), deathSize_);
	deathForm->addRow(deathShowTitle_);
	deathForm->addRow(deathUseCustomText_);
	deathForm->addRow(QStringLiteral("Label"), deathCustomText_);
	overlayTabs->addTab(deathPane, QStringLiteral("Deaths"));

	auto *shotPane = new QWidget();
	auto *shotForm = new QFormLayout(shotPane);
	shotColor_ = new QLineEdit(QStringLiteral("#AAAAAA"));
	configureColorField(shotColor_);
	shotSize_ = new QSpinBox();
	configureSizeField(shotSize_);
	shotCustomText_ = new QLineEdit(QStringLiteral("Shots"));
	shotCustomText_->setMaxLength(15);
	shotForm->addRow(QStringLiteral("Color"), shotColor_);
	shotForm->addRow(QStringLiteral("Font size"), shotSize_);
	shotForm->addRow(QStringLiteral("Label"), shotCustomText_);
	overlayTabs->addTab(shotPane, QStringLiteral("Shots"));

	auto *creditsPane = new QWidget();
	auto *creditsForm = new QFormLayout(creditsPane);
	creditsTitlesMode_ = new QComboBox();
	creditsTitlesMode_->addItem(QStringLiteral("None"), QStringLiteral("none"));
	creditsTitlesMode_->addItem(QStringLiteral("Latest"), QStringLiteral("latest"));
	creditsTitlesMode_->addItem(QStringLiteral("All"), QStringLiteral("all"));
	creditsTitlesMode_->setCurrentIndex(1);
	creditsShowAvg_ = new QCheckBox(QStringLiteral("Show average viewers"));
	creditsShowAvg_->setChecked(true);
	creditsShowBoxArt_ = new QCheckBox(QStringLiteral("Show game box art"));
	creditsShowBoxArt_->setChecked(true);
	creditsScrollSpeed_ = new QSpinBox();
	creditsScrollSpeed_->setRange(10, 200);
	creditsScrollSpeed_->setValue(40);
	creditsScrollSpeed_->setSuffix(QStringLiteral(" px/sec"));
	creditsBannerText_ = new QLineEdit();
	creditsBannerText_->setMaxLength(200);
	creditsBannerPosition_ = new QComboBox();
	creditsBannerPosition_->addItem(QStringLiteral("Top"), QStringLiteral("top"));
	creditsBannerPosition_->addItem(QStringLiteral("Bottom"), QStringLiteral("bottom"));
	creditsForm->addRow(QStringLiteral("Titles"), creditsTitlesMode_);
	creditsForm->addRow(creditsShowAvg_);
	creditsForm->addRow(creditsShowBoxArt_);
	creditsForm->addRow(QStringLiteral("Scroll speed"), creditsScrollSpeed_);
	creditsForm->addRow(QStringLiteral("Banner text"), creditsBannerText_);
	creditsForm->addRow(QStringLiteral("Banner position"), creditsBannerPosition_);
	overlayTabs->addTab(creditsPane, QStringLiteral("Credits"));
	tabs->addTab(overlaysTab, QStringLiteral("Overlays"));

	auto *sourcesTab = new QWidget();
	auto *sourcesLayout = new QVBoxLayout(sourcesTab);
	auto *sourcesHelp = new QLabel(QStringLiteral(
		"Install or update Bacons Helper Browser Sources in the current OBS scene. "
		"Existing sources keep their scene transforms while their URL is synchronized."));
	sourcesHelp->setWordWrap(true);
	sourcesLayout->addWidget(sourcesHelp);
	const QList<QPair<QString, QString>> browserSources = {
		{QStringLiteral("streamEvents"), QStringLiteral("Stream Events")},
		{QStringLiteral("countdown"), QStringLiteral("Countdown")},
		{QStringLiteral("eventCountdown"), QStringLiteral("Event Countdown")},
		{QStringLiteral("winLoss"), QStringLiteral("Win / Loss")},
		{QStringLiteral("deathCounter"), QStringLiteral("Death Counter")},
		{QStringLiteral("shotCounter"), QStringLiteral("Shot Counter")},
		{QStringLiteral("credits"), QStringLiteral("Credits")},
	};
	for (const auto &source : browserSources) {
		auto *button = new QPushButton(QStringLiteral("Install / Update %1").arg(source.second));
		sourceInstallButtons_.insert(source.first, button);
		connect(button, &QPushButton::clicked, this,
				[this, key = source.first] { installBrowserSource(key); });
		sourcesLayout->addWidget(button);
	}
	sourceStatus_ = new QLabel(QStringLiteral("Refresh after pairing to load Browser Source URLs."));
	sourceStatus_->setWordWrap(true);
	sourcesLayout->addWidget(sourceStatus_);
	sourcesLayout->addStretch();
	tabs->addTab(sourcesTab, QStringLiteral("OBS Sources"));

	auto *countdownTab = new QWidget();
	auto *countdownLayout = new QVBoxLayout(countdownTab);
	auto *countdownRow = new QHBoxLayout();
	countdownSeconds_ = new QSpinBox();
	countdownSeconds_->setRange(1, 86400);
	countdownSeconds_->setValue(60);
	countdownSeconds_->setSuffix(QStringLiteral(" seconds"));
	countdownStartButton_ = new QPushButton(QStringLiteral("Start Countdown"));
	countdownCancelButton_ = new QPushButton(QStringLiteral("Cancel"));
	countdownRow->addWidget(countdownSeconds_);
	countdownRow->addWidget(countdownStartButton_);
	countdownRow->addWidget(countdownCancelButton_);
	auto *presetRow = new QHBoxLayout();
	countdownPreset30_ = new QPushButton(QStringLiteral("30s"));
	countdownPreset60_ = new QPushButton(QStringLiteral("1m"));
	countdownPreset120_ = new QPushButton(QStringLiteral("2m"));
	countdownPreset300_ = new QPushButton(QStringLiteral("5m"));
	presetRow->addWidget(countdownPreset30_);
	presetRow->addWidget(countdownPreset60_);
	presetRow->addWidget(countdownPreset120_);
	presetRow->addWidget(countdownPreset300_);
	countdownStatus_ = new QLabel(QStringLiteral("Countdown: inactive"));
	countdownStatus_->setWordWrap(true);
	countdownLayout->addLayout(countdownRow);
	countdownLayout->addLayout(presetRow);
	countdownLayout->addWidget(countdownStatus_);
	countdownOptionsStatus_ = new QLabel(QStringLiteral("Refresh to load chat announcement settings."));
	countdownOptionsStatus_->setWordWrap(true);
	countdownLayout->addWidget(countdownOptionsStatus_);
	countdownOptionsPanel_ = new QWidget();
	auto *chatForm = new QFormLayout(countdownOptionsPanel_);
	const QList<QPair<QString, QString>> chatOptions = {
		{QStringLiteral("remainingEnabled"), QStringLiteral("Announce Remaining Time")},
		{QStringLiteral("finalSeconds"), QStringLiteral("Final Five-Second Count")},
		{QStringLiteral("completionEnabled"), QStringLiteral("Completion Announcement")},
		{QStringLiteral("startEnabled"), QStringLiteral("Command Start Announcement")}};
	for (const auto &option : chatOptions) {
		auto *toggle = new QCheckBox(option.second);
		toggle->setChecked(true);
		countdownChatToggles_.insert(option.first, toggle);
		chatForm->addRow(toggle);
	}
	countdownInterval_ = new QSpinBox();
	countdownInterval_->setRange(0, 3600);
	countdownInterval_->setSpecialValueText(QStringLiteral("Automatic"));
	countdownInterval_->setSuffix(QStringLiteral(" seconds"));
	countdownInterval_->setToolTip(QStringLiteral("Automatic (0), or 5–3600 seconds."));
	chatForm->addRow(QStringLiteral("Posting Interval"), countdownInterval_);
	countdownSaveDefaults_ = new QPushButton(QStringLiteral("Save Chat Defaults"));
	chatForm->addRow(countdownSaveDefaults_);
	countdownOptionsPanel_->setEnabled(false);
	countdownLayout->addWidget(countdownOptionsPanel_);
	auto *chatHelp = new QLabel(QStringLiteral("Start and preset buttons use these choices for the next run. Save Chat Defaults also applies them to future countdowns from chat and the dashboard. Active timers keep their current choices. The start announcement setting applies to the Twitch command."));
	chatHelp->setWordWrap(true);
	countdownLayout->addWidget(chatHelp);
	connect(countdownSaveDefaults_, &QPushButton::clicked, this, [this] {
		if (countdownInterval_->value() > 0 && countdownInterval_->value() < 5) {
			setStatus(QStringLiteral("Choose Automatic or an interval of at least 5 seconds."), false);
			return;
		}
		streamControlRequest("PUT", QStringLiteral("/api/obs-plugin/countdown/settings"),
			{{QStringLiteral("settings"), countdownChatOptions()}}, [this](const QJsonObject &) {
				setStatus(QStringLiteral("✓ Countdown chat defaults saved."), true);
			});
	});
	countdownLayout->addStretch();
	auto *countdownScroll = new QScrollArea();
	countdownScroll->setWidgetResizable(true);
	countdownScroll->setWidget(countdownTab);
	tabs->addTab(countdownScroll, QStringLiteral("Countdown"));

	eventCountdownPanel_ = new EventCountdownPanel(
		[this](const QJsonObject &payload) { requestEventCountdown(payload); },
		[this] { installBrowserSource(QStringLiteral("eventCountdown")); });
	auto *eventCountdownScroll = new QScrollArea();
	eventCountdownScroll->setWidgetResizable(true);
	eventCountdownScroll->setWidget(eventCountdownPanel_);
	tabs->addTab(eventCountdownScroll, QStringLiteral("Event Countdown"));
	connect(tabs, &QTabWidget::currentChanged, this, [this, tabs, eventCountdownScroll](int index) {
		if (tabs->widget(index) == eventCountdownScroll) eventCountdownPanel_->loadIfNeeded();
	});

	auto *discordTab = new QWidget();
	auto *discordLayout = new QVBoxLayout(discordTab);
	discordStatus_ = new QLabel(QStringLiteral("Refresh to load Discord stream notifications."));
	discordStatus_->setWordWrap(true);
	discordLayout->addWidget(discordStatus_);
	auto *discordDashboard = new QPushButton(QStringLiteral("Connect Discord / Choose Destination"));
	discordLayout->addWidget(discordDashboard);
	connect(discordDashboard, &QPushButton::clicked, this, [this] {
		QUrl url = dashboardLinks_.value(QStringLiteral("dashboard"));
		if (!url.isValid() || url.isEmpty()) return;
		url.setFragment(QStringLiteral("discord-streams"));
		QDesktopServices::openUrl(url);
	});
	discordOptionsPanel_ = new QWidget();
	auto *discordForm = new QFormLayout(discordOptionsPanel_);
	const QList<QPair<QString, QString>> discordOptions = {
		{QStringLiteral("own"), QStringLiteral("Announce My Stream")},
		{QStringLiteral("watched"), QStringLiteral("Announce Watched Streams")},
		{QStringLiteral("ownSilent"), QStringLiteral("Send My Stream Silently")},
		{QStringLiteral("updateOnChange"), QStringLiteral("Update Title / Category Changes")},
		{QStringLiteral("deleteOnEnd"), QStringLiteral("Delete When Stream Ends")}};
	for (const auto &option : discordOptions) {
		auto *toggle = new QCheckBox(option.second);
		discordToggles_.insert(option.first, toggle);
		discordForm->addRow(toggle);
	}
	discordRefresh_ = new QComboBox();
	for (const int minutes : {0, 10, 15, 30, 60})
		discordRefresh_->addItem(minutes == 0 ? QStringLiteral("Off") : QStringLiteral("%1 minutes").arg(minutes), minutes);
	discordForm->addRow(QStringLiteral("Periodic Refresh"), discordRefresh_);
	auto *discordSave = new QPushButton(QStringLiteral("Save Notification Settings"));
	discordForm->addRow(discordSave);
	connect(discordSave, &QPushButton::clicked, this, [this] {
		QJsonObject settings;
		for (auto it = discordToggles_.cbegin(); it != discordToggles_.cend(); ++it)
			settings.insert(it.key(), it.value()->isChecked());
		settings.insert(QStringLiteral("refreshMinutes"), discordRefresh_->currentData().toInt());
		streamControlRequest("PATCH", QStringLiteral("/api/obs-plugin/discord-streams"),
			{{QStringLiteral("settings"), settings}}, [this](const QJsonObject &) {
				setStatus(QStringLiteral("✓ Discord notification settings saved."), true);
			});
	});
	discordStreamer_ = new QComboBox();
	discordForm->addRow(QStringLiteral("Watched Streamer"), discordStreamer_);
	auto *silentButton = new QPushButton(QStringLiteral("Send Silently"));
	auto *notifyButton = new QPushButton(QStringLiteral("Enable Notifications"));
	auto *removeButton = new QPushButton(QStringLiteral("Remove Streamer"));
	discordForm->addRow(silentButton, notifyButton);
	discordForm->addRow(removeButton);
	const auto watchAction = [this](const QString &action, bool silent) {
		if (discordStreamer_->currentIndex() < 0) return;
		streamControlRequest("POST", QStringLiteral("/api/obs-plugin/discord-streams/watch"),
			{{QStringLiteral("action"), action}, {QStringLiteral("sourceId"), discordStreamer_->currentData().toString()},
			 {QStringLiteral("silent"), silent}}, [this](const QJsonObject &) { refreshStreamControls(false); });
	};
	connect(silentButton, &QPushButton::clicked, this, [watchAction] { watchAction(QStringLiteral("silent"), true); });
	connect(notifyButton, &QPushButton::clicked, this, [watchAction] { watchAction(QStringLiteral("silent"), false); });
	connect(removeButton, &QPushButton::clicked, this, [watchAction] { watchAction(QStringLiteral("remove"), false); });
	discordAddLogin_ = new QLineEdit();
	discordAddLogin_->setPlaceholderText(QStringLiteral("Twitch username"));
	auto *addStreamer = new QPushButton(QStringLiteral("Add Streamer"));
	discordForm->addRow(discordAddLogin_, addStreamer);
	connect(addStreamer, &QPushButton::clicked, this, [this] {
		streamControlRequest("POST", QStringLiteral("/api/obs-plugin/discord-streams/watch"),
			{{QStringLiteral("action"), QStringLiteral("add")}, {QStringLiteral("login"), discordAddLogin_->text().trimmed()}},
			[this](const QJsonObject &) { discordAddLogin_->clear(); refreshStreamControls(false); });
	});
	discordOptionsPanel_->setEnabled(false);
	discordLayout->addWidget(discordOptionsPanel_);
	auto *discordHelp = new QLabel(QStringLiteral("Silent posts still appear and update, without Discord push or desktop notifications. All embed edits respect a ten-minute minimum. Settings are shared with the dashboard. Refresh reloads saved settings and replaces unsaved edits."));
	discordHelp->setWordWrap(true);
	discordLayout->addWidget(discordHelp);
	discordLayout->addStretch();
	auto *discordScroll = new QScrollArea();
	discordScroll->setWidgetResizable(true);
	discordScroll->setWidget(discordTab);
	tabs->addTab(discordScroll, QStringLiteral("Discord Streams"));


	auto *liveTab = new QWidget();
	auto *liveOuter = new QVBoxLayout(liveTab);
	auto *liveScroll = new QScrollArea();
	liveScroll->setWidgetResizable(true);
	auto *liveContent = new QWidget();
	auto *liveLayout = new QVBoxLayout(liveContent);

	auto *deathControls = new QGroupBox(QStringLiteral("Death Counters"));
	auto *deathControlsLayout = new QVBoxLayout(deathControls);
	deathCounterSelect_ = new QComboBox();
	deathCounterValue_ = new QLabel(QStringLiteral("Select a saved game counter."));
	deathCounterValue_->setWordWrap(true);
	auto *deathAdjustRow = new QHBoxLayout();
	deathCounterMinusButton_ = new QPushButton(QStringLiteral("-1"));
	deathCounterPlusButton_ = new QPushButton(QStringLiteral("+1"));
	deathCounterResetButton_ = new QPushButton(QStringLiteral("Reset"));
	deathAdjustRow->addWidget(deathCounterMinusButton_);
	deathAdjustRow->addWidget(deathCounterPlusButton_);
	deathAdjustRow->addWidget(deathCounterResetButton_);
	auto *deathSetRow = new QHBoxLayout();
	deathCounterSetValue_ = new QSpinBox();
	deathCounterSetValue_->setRange(0, 999999);
	deathCounterSetButton_ = new QPushButton(QStringLiteral("Set Count"));
	deathSetRow->addWidget(deathCounterSetValue_, 1);
	deathSetRow->addWidget(deathCounterSetButton_);
	deathControlsLayout->addWidget(deathCounterSelect_);
	deathControlsLayout->addWidget(deathCounterValue_);
	deathControlsLayout->addLayout(deathAdjustRow);
	deathControlsLayout->addLayout(deathSetRow);
	liveLayout->addWidget(deathControls);

	auto *loyaltyControls = new QGroupBox(QStringLiteral("Loyalty Points"));
	auto *loyaltyLayout = new QFormLayout(loyaltyControls);
	loyaltyEnabled_ = new QCheckBox(QStringLiteral("Enable Loyalty Points"));
	loyaltyCurrency_ = new QLineEdit(QStringLiteral("Points"));
	loyaltyCurrency_->setMaxLength(40);
	loyaltyAmount_ = new QSpinBox();
	loyaltyAmount_->setRange(0, 1000000000);
	loyaltyInterval_ = new QSpinBox();
	loyaltyInterval_->setRange(3, 10);
	loyaltyInterval_->setSuffix(QStringLiteral(" min"));
	loyaltyTicketCost_ = new QSpinBox();
	loyaltyTicketCost_->setRange(1, 1000000000);
	loyaltyMaxTickets_ = new QSpinBox();
	loyaltyMaxTickets_->setRange(0, 100000);
	loyaltyMaxTickets_->setSpecialValueText(QStringLiteral("Unlimited"));
	loyaltyRafflePoints_ = new QSpinBox();
	loyaltyRafflePoints_->setRange(1, 1000000000);
	loyaltyRaffleDuration_ = new QSpinBox();
	loyaltyRaffleDuration_->setRange(10, 3600);
	loyaltyRaffleDuration_->setSuffix(QStringLiteral(" sec"));
	loyaltySaveButton_ = new QPushButton(QStringLiteral("Save Loyalty Settings"));
	loyaltySummary_ = new QLabel(QStringLiteral("Loyalty data will appear after refresh."));
	loyaltySummary_->setWordWrap(true);
	loyaltyLayout->addRow(loyaltyEnabled_);
	loyaltyLayout->addRow(QStringLiteral("Currency"), loyaltyCurrency_);
	loyaltyLayout->addRow(QStringLiteral("Points / interval"), loyaltyAmount_);
	loyaltyLayout->addRow(QStringLiteral("Award interval"), loyaltyInterval_);
	loyaltyLayout->addRow(QStringLiteral("Ticket cost"), loyaltyTicketCost_);
	loyaltyLayout->addRow(QStringLiteral("Max tickets"), loyaltyMaxTickets_);
	loyaltyLayout->addRow(QStringLiteral("Raffle award"), loyaltyRafflePoints_);
	loyaltyLayout->addRow(QStringLiteral("Raffle duration"), loyaltyRaffleDuration_);
	loyaltyLayout->addRow(loyaltySaveButton_);
	loyaltyLayout->addRow(loyaltySummary_);
	liveLayout->addWidget(loyaltyControls);

	auto *giveawayControls = new QGroupBox(QStringLiteral("Giveaway / Raffle"));
	auto *giveawayLayout = new QVBoxLayout(giveawayControls);
	giveawayStatus_ = new QLabel(QStringLiteral("No giveaway state loaded."));
	giveawayStatus_->setWordWrap(true);
	giveawayName_ = new QLineEdit();
	giveawayName_->setMaxLength(100);
	giveawayName_->setPlaceholderText(QStringLiteral("Giveaway name"));
	auto *giveawayLifecycle = new QHBoxLayout();
	giveawayStartButton_ = new QPushButton(QStringLiteral("Start"));
	giveawayPauseButton_ = new QPushButton(QStringLiteral("Pause"));
	giveawayResumeButton_ = new QPushButton(QStringLiteral("Resume"));
	giveawayEndButton_ = new QPushButton(QStringLiteral("End"));
	giveawayLifecycle->addWidget(giveawayStartButton_);
	giveawayLifecycle->addWidget(giveawayPauseButton_);
	giveawayLifecycle->addWidget(giveawayResumeButton_);
	giveawayLifecycle->addWidget(giveawayEndButton_);
	auto *winnerRow = new QHBoxLayout();
	giveawayWinnerCount_ = new QSpinBox();
	giveawayWinnerCount_->setRange(1, 10);
	giveawayPickButton_ = new QPushButton(QStringLiteral("Pick Winner(s)"));
	winnerRow->addWidget(giveawayWinnerCount_);
	winnerRow->addWidget(giveawayPickButton_, 1);
	auto *raffleRow = new QHBoxLayout();
	raffleStartButton_ = new QPushButton(QStringLiteral("Start Raffle"));
	raffleCancelButton_ = new QPushButton(QStringLiteral("Cancel Raffle"));
	raffleRow->addWidget(raffleStartButton_);
	raffleRow->addWidget(raffleCancelButton_);
	giveawayLayout->addWidget(giveawayStatus_);
	giveawayLayout->addWidget(giveawayName_);
	giveawayLayout->addLayout(giveawayLifecycle);
	giveawayLayout->addLayout(winnerRow);
	giveawayLayout->addLayout(raffleRow);
	liveLayout->addWidget(giveawayControls);

	auto *walkOnControls = new QGroupBox(QStringLiteral("Walk-Ons"));
	auto *walkOnLayout = new QFormLayout(walkOnControls);
	walkOnSelect_ = new QComboBox();
	walkOnSummary_ = new QLabel(QStringLiteral("Select a configured Walk-On user."));
	walkOnSummary_->setWordWrap(true);
	walkOnEnabled_ = new QCheckBox(QStringLiteral("Enabled"));
	walkOnOverlay_ = new QCheckBox(QStringLiteral("Show Stream Events overlay"));
	walkOnShoutout_ = new QCheckBox(QStringLiteral("Automatic shoutout"));
	walkOnAnnouncement_ = new QCheckBox(QStringLiteral("Chat announcement"));
	walkOnColor_ = new QComboBox();
	for (const QString &color : {QStringLiteral("primary"), QStringLiteral("blue"), QStringLiteral("green"),
								QStringLiteral("orange"), QStringLiteral("purple")})
		walkOnColor_->addItem(color.left(1).toUpper() + color.mid(1), color);
	walkOnSaveButton_ = new QPushButton(QStringLiteral("Save Walk-On Settings"));
	walkOnTestButton_ = new QPushButton(QStringLiteral("Preview Overlay"));
	auto *walkOnButtons = new QWidget();
	auto *walkOnButtonsLayout = new QHBoxLayout(walkOnButtons);
	walkOnButtonsLayout->setContentsMargins(0, 0, 0, 0);
	walkOnButtonsLayout->addWidget(walkOnSaveButton_);
	walkOnButtonsLayout->addWidget(walkOnTestButton_);
	walkOnLayout->addRow(QStringLiteral("User"), walkOnSelect_);
	walkOnLayout->addRow(walkOnSummary_);
	walkOnLayout->addRow(walkOnEnabled_);
	walkOnLayout->addRow(walkOnOverlay_);
	walkOnLayout->addRow(walkOnShoutout_);
	walkOnLayout->addRow(walkOnAnnouncement_);
	walkOnLayout->addRow(QStringLiteral("Announcement color"), walkOnColor_);
	walkOnLayout->addRow(walkOnButtons);
	liveLayout->addWidget(walkOnControls);

	liveLayout->addStretch();
	liveScroll->setWidget(liveContent);
	liveOuter->addWidget(liveScroll);
	tabs->addTab(liveTab, QStringLiteral("Live Controls"));

	auto *toolsTab = new QWidget();
	auto *toolsLayout = new QVBoxLayout(toolsTab);
	const QList<QPair<QString, QString>> tools = {
		{QStringLiteral("dashboard"), QStringLiteral("Open full Dashboard")},
		{QStringLiteral("overlays"), QStringLiteral("OBS Overlays")},
		{QStringLiteral("miniGame"), QStringLiteral("Custom Mini-Game")},
		{QStringLiteral("timedActions"), QStringLiteral("Timed Actions")},
		{QStringLiteral("giveaway"), QStringLiteral("Loyalty / Giveaway")},
		{QStringLiteral("walkOns"), QStringLiteral("Walk-On Messages")},
	};
	for (const auto &tool : tools) {
		auto *button = new QPushButton(tool.second);
		connect(button, &QPushButton::clicked, this, [this, key = tool.first] { openDashboardLink(key); });
		toolsLayout->addWidget(button);
	}
	toolsLayout->addStretch();
	tabs->addTab(toolsTab, QStringLiteral("More"));

	auto *commandHistoryTab = new QWidget();
	auto *commandHistoryLayout = new QVBoxLayout(commandHistoryTab);
	auto *commandHistoryToolbar = new QHBoxLayout();
	commandHistorySearch_ = new QLineEdit();
	commandHistorySearch_->setPlaceholderText(QStringLiteral("Search this page"));
	commandHistorySearch_->setAccessibleName(QStringLiteral("Search command history"));
	commandHistorySearch_->setClearButtonEnabled(true);
	commandHistoryLatest_ = new QPushButton(QStringLiteral("Latest"));
	commandHistoryOlder_ = new QPushButton(QStringLiteral("Older"));
	commandHistoryToolbar->addWidget(commandHistorySearch_, 1);
	commandHistoryToolbar->addWidget(commandHistoryLatest_);
	commandHistoryToolbar->addWidget(commandHistoryOlder_);
	commandHistoryLayout->addLayout(commandHistoryToolbar);

	commandHistoryTree_ = new QTreeWidget();
	commandHistoryTree_->setColumnCount(4);
	commandHistoryTree_->setHeaderLabels({QStringLiteral("Time"), QStringLiteral("User"),
					       QStringLiteral("Command"), QStringLiteral("Output")});
	commandHistoryTree_->setRootIsDecorated(false);
	commandHistoryTree_->setAlternatingRowColors(true);
	commandHistoryTree_->setUniformRowHeights(true);
	commandHistoryTree_->setSelectionMode(QAbstractItemView::SingleSelection);
	commandHistoryTree_->header()->setSectionResizeMode(QHeaderView::Interactive);
	commandHistoryTree_->setColumnWidth(0, 118);
	commandHistoryTree_->setColumnWidth(1, 90);
	commandHistoryTree_->setColumnWidth(2, 108);
	commandHistoryLayout->addWidget(commandHistoryTree_, 1);

	commandHistoryOutput_ = new QPlainTextEdit();
	commandHistoryOutput_->setReadOnly(true);
	commandHistoryOutput_->setAccessibleName(QStringLiteral("Recorded command output"));
	commandHistoryOutput_->setPlaceholderText(QStringLiteral("Select a command to read its recorded output."));
	commandHistoryOutput_->setMaximumHeight(90);
	commandHistoryLayout->addWidget(commandHistoryOutput_);
	commandHistoryStatus_ = new QLabel(QStringLiteral("Pair to load command history."));
	commandHistoryStatus_->setWordWrap(true);
	commandHistoryLayout->addWidget(commandHistoryStatus_);
	const int commandHistoryIndex = tabs->addTab(commandHistoryTab, QStringLiteral("Command History"));
	auto *openCommandHistory = new QPushButton(QStringLiteral("Command History"));
	toolsLayout->insertWidget(toolsLayout->count() - 1, openCommandHistory);
	connect(openCommandHistory, &QPushButton::clicked, this, [tabs, commandHistoryTab] {
		tabs->setCurrentWidget(commandHistoryTab);
	});

	connect(commandHistoryLatest_, &QPushButton::clicked, this, [this] { refreshCommandHistory(); });
	connect(commandHistoryOlder_, &QPushButton::clicked, this, [this] { refreshCommandHistory(commandHistoryNextBefore_); });
	connect(commandHistorySearch_, &QLineEdit::textChanged, this, [this] { filterCommandHistory(); });
	connect(commandHistoryTree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *item) {
		const QString output = item ? item->data(3, Qt::UserRole).toString() : QString{};
		commandHistoryOutput_->setPlainText(item && output.isEmpty() ? QStringLiteral("No output recorded") : output);
	});

	connect(pairButton_, &QPushButton::clicked, this, &BaconsHelperDock::pair);
	connect(disconnectButton_, &QPushButton::clicked, this, &BaconsHelperDock::disconnectAccount);
	connect(refreshButton_, &QPushButton::clicked, this, &BaconsHelperDock::refresh);
	connect(countdownStartButton_, &QPushButton::clicked, this, &BaconsHelperDock::startCountdown);
	connect(countdownCancelButton_, &QPushButton::clicked, this, &BaconsHelperDock::cancelCountdown);
	connect(countdownPreset30_, &QPushButton::clicked, this, [this] { startCountdownPreset(30); });
	connect(countdownPreset60_, &QPushButton::clicked, this, [this] { startCountdownPreset(60); });
	connect(countdownPreset120_, &QPushButton::clicked, this, [this] { startCountdownPreset(120); });
	connect(countdownPreset300_, &QPushButton::clicked, this, [this] { startCountdownPreset(300); });
	connect(testEventButton_, &QPushButton::clicked, this, &BaconsHelperDock::testStreamEvent);
	connect(historyRefreshButton_, &QPushButton::clicked, this, [this] { refreshEventHistory(); });
	connect(historyFilter_, &QComboBox::currentIndexChanged, this, [this](int) { filterEventHistory(); });
	connect(historySearch_, &QLineEdit::textChanged, this, [this](const QString &) { filterEventHistory(); });
	connect(deathCounterSelect_, &QComboBox::currentIndexChanged, this, [this](int) { updateDeathCounterSelection(); });
	connect(deathCounterMinusButton_, &QPushButton::clicked, this, [this] { runDeathCounterAction(QStringLiteral("decrement")); });
	connect(deathCounterPlusButton_, &QPushButton::clicked, this, [this] { runDeathCounterAction(QStringLiteral("increment")); });
	connect(deathCounterResetButton_, &QPushButton::clicked, this, [this] { runDeathCounterAction(QStringLiteral("reset")); });
	connect(deathCounterSetButton_, &QPushButton::clicked, this, [this] { runDeathCounterAction(QStringLiteral("set"), deathCounterSetValue_->value()); });
	connect(loyaltyEnabled_, &QCheckBox::toggled, this, [this](bool enabled) {
		if (!applyingState_) setLoyaltyActive(enabled);
	});
	connect(loyaltySaveButton_, &QPushButton::clicked, this, &BaconsHelperDock::saveLoyaltySettings);
	connect(giveawayStartButton_, &QPushButton::clicked, this, [this] { runGiveawayAction(QStringLiteral("start")); });
	connect(giveawayPauseButton_, &QPushButton::clicked, this, [this] { runGiveawayAction(QStringLiteral("pause")); });
	connect(giveawayResumeButton_, &QPushButton::clicked, this, [this] { runGiveawayAction(QStringLiteral("resume")); });
	connect(giveawayEndButton_, &QPushButton::clicked, this, [this] { runGiveawayAction(QStringLiteral("end")); });
	connect(giveawayPickButton_, &QPushButton::clicked, this, [this] { runGiveawayAction(QStringLiteral("pick-winners")); });
	connect(raffleStartButton_, &QPushButton::clicked, this, [this] { runGiveawayAction(QStringLiteral("start-raffle")); });
	connect(raffleCancelButton_, &QPushButton::clicked, this, [this] { runGiveawayAction(QStringLiteral("cancel-raffle")); });
	connect(walkOnSelect_, &QComboBox::currentIndexChanged, this, [this](int) { updateWalkOnSelection(); });
	connect(walkOnSaveButton_, &QPushButton::clicked, this, &BaconsHelperDock::saveWalkOnSettings);
	connect(walkOnTestButton_, &QPushButton::clicked, this, &BaconsHelperDock::testWalkOn);

	for (auto it = channelToggles_.begin(); it != channelToggles_.end(); ++it) {
		const QString key = it.key();
		connect(it.value(), &QCheckBox::toggled, this, [this, key](bool checked) {
			if (!applyingState_)
				saveChannelToggle(key, checked);
		});
	}
	for (auto it = eventToggles_.begin(); it != eventToggles_.end(); ++it) {
		const QString key = it.key();
		connect(it.value(), &QCheckBox::toggled, this, [this, key](bool checked) {
			if (!applyingState_)
				saveStreamEvent(key, checked);
		});
	}

	const auto saveOverlayOnToggle = [this](QCheckBox *toggle, const QString &key) {
		connect(toggle, &QCheckBox::toggled, this, [this, key](bool) {
			if (!applyingState_) saveOverlaySettings(key);
		});
	};
	const auto saveOverlayOnSpin = [this](QSpinBox *spin, const QString &key) {
		connect(spin, &QSpinBox::valueChanged, this, [this, key](int) {
			if (!applyingState_) saveOverlaySettings(key);
		});
	};
	const auto saveOverlayOnEdit = [this](QLineEdit *edit, const QString &key) {
		connect(edit, &QLineEdit::editingFinished, this, [this, key, edit] {
			if (!applyingState_ && edit->hasAcceptableInput()) saveOverlaySettings(key);
		});
	};

	for (auto *toggle : {winLossGameTitle_, winLossRatio_, winLossWinPercent_, winLossLossPercent_, winLossLastGame_})
		saveOverlayOnToggle(toggle, QStringLiteral("winloss"));
	saveOverlayOnSpin(winLossSize_, QStringLiteral("winloss"));
	saveOverlayOnEdit(winLossColor_, QStringLiteral("winloss"));
	for (auto *toggle : {deathShowTitle_, deathUseCustomText_})
		saveOverlayOnToggle(toggle, QStringLiteral("deathcounter"));
	connect(deathUseCustomText_, &QCheckBox::toggled, deathCustomText_, &QWidget::setEnabled);
	saveOverlayOnSpin(deathSize_, QStringLiteral("deathcounter"));
	saveOverlayOnEdit(deathColor_, QStringLiteral("deathcounter"));
	saveOverlayOnEdit(deathCustomText_, QStringLiteral("deathcounter"));
	saveOverlayOnSpin(shotSize_, QStringLiteral("shotcounter"));
	saveOverlayOnEdit(shotColor_, QStringLiteral("shotcounter"));
	saveOverlayOnEdit(shotCustomText_, QStringLiteral("shotcounter"));
	saveOverlayOnToggle(creditsShowAvg_, QStringLiteral("credits"));
	saveOverlayOnToggle(creditsShowBoxArt_, QStringLiteral("credits"));
	saveOverlayOnSpin(creditsScrollSpeed_, QStringLiteral("credits"));
	saveOverlayOnEdit(creditsBannerText_, QStringLiteral("credits"));
	connect(creditsTitlesMode_, &QComboBox::currentTextChanged, this, [this](const QString &) {
		if (!applyingState_) saveOverlaySettings(QStringLiteral("credits"));
	});
	connect(creditsBannerPosition_, &QComboBox::currentTextChanged, this, [this](const QString &) {
		if (!applyingState_) saveOverlaySettings(QStringLiteral("credits"));
	});

	// Resolve older saved indices before reordering the dropdown.
	QSettings navigation(configPath(), QSettings::IniFormat);
	const int legacyIndex = qBound(0, navigation.value(QStringLiteral("ui/tab"), 0).toInt(), tabs->count() - 1);
	const QString savedSection = navigation.value(QStringLiteral("ui/section"), tabs->tabText(legacyIndex)).toString();
	tabs->tabBar()->moveTab(commandHistoryIndex, tabs->indexOf(historyTab));
	buildQuotesTab(tabs);
	tabs->tabBar()->moveTab(tabs->indexOf(toolsTab), tabs->count() - 1);
	for (int index = 0; index < tabs->count(); ++index)
		navigationSelector->addItem(tabs->tabText(index));
	connect(navigationSelector, qOverload<int>(&QComboBox::currentIndexChanged), tabs, &QTabWidget::setCurrentIndex);
	connect(tabs, &QTabWidget::currentChanged, navigationSelector, &QComboBox::setCurrentIndex);
	tabs->setCurrentIndex(qMax(0, navigationSelector->findText(savedSection)));
	quotesSelected_ = tabs->currentWidget() == quotesTab_;
	commandHistorySelected_ = tabs->currentWidget() == commandHistoryTab;
	connect(tabs, &QTabWidget::currentChanged, this, [this, tabs, commandHistoryTab](int index) {
		QSettings settings(configPath(), QSettings::IniFormat);
		settings.setValue(QStringLiteral("ui/section"), tabs->tabText(index));
		quotesSelected_ = tabs->currentWidget() == quotesTab_;
		if (quotesSelected_ && !quotesReady_)
			loadQuotes(0);
		commandHistorySelected_ = tabs->currentWidget() == commandHistoryTab;
		if (commandHistorySelected_ && commandHistoryBefore_.isEmpty())
			refreshCommandHistory();
	});
	refreshTimer_ = new QTimer(this);
	refreshTimer_->setInterval(30000);
	connect(refreshTimer_, &QTimer::timeout, this, [this] {
		if (!token_.isEmpty()) refresh();
	});
	refreshTimer_->start();
	countdownTickTimer_ = new QTimer(this);
	countdownTickTimer_->setInterval(1000);
	connect(countdownTickTimer_, &QTimer::timeout, this, &BaconsHelperDock::updateCountdownStatus);
	countdownTickTimer_->start();
}

void BaconsHelperDock::loadLocalSettings()
{
	QSettings settings(configPath(), QSettings::IniFormat);
	const QString server = settings.value(QStringLiteral("server"), QString::fromLatin1(kDefaultServer)).toString();
	serverUrl_->setText(server);

#ifdef BH_HAVE_LIBSECRET
	QString lookupError;
	token_ = secretServiceLookup(server, &lookupError);
	if (!lookupError.isEmpty())
		credentialStorageWarning_ = lookupError;

	// Migrate credentials written by the early Linux prototype. "scoped:" was
	// only Base64 and therefore was not encrypted at rest.
	const QString legacy = settings.value(QStringLiteral("credential")).toString();
	if (legacy.startsWith(QStringLiteral("scoped:"))) {
		const QString migrated = QString::fromUtf8(QByteArray::fromBase64(legacy.mid(7).toLatin1()));
		// Never leave the reversible legacy value on disk, even when a Secret
		// Service entry already exists or the legacy value is malformed.
		settings.remove(QStringLiteral("credential"));
		settings.sync();
		if (token_.isEmpty() && !migrated.isEmpty()) {
			QString migrationError;
			if (secretServiceStore(server, migrated, &migrationError)) {
				token_ = migrated;
				credentialStorageWarning_.clear();
				settings.setValue(QStringLiteral("credential"), QStringLiteral("secret-service"));
				settings.sync();
			} else {
				// Keep it in memory for this OBS session so the user can repair
				// their keyring or re-pair; it is no longer persisted insecurely.
				token_ = migrated;
				credentialStorageWarning_ = migrationError;
			}
		}
	}
#else
	const QString storedCredential = settings.value(QStringLiteral("credential")).toString();
#ifdef _WIN32
	token_ = unprotectToken(storedCredential);
#else
	// Session-only Linux/Flatpak builds must not retain the reversible Base64
	// credential used by the early prototype. Remove it on sight.
	if (storedCredential.startsWith(QStringLiteral("scoped:"))) {
		settings.remove(QStringLiteral("credential"));
		settings.sync();
	}
	token_.clear();
#endif
#endif
}

bool BaconsHelperDock::saveLocalSettings(QString *credentialError)
{
	QSettings settings(configPath(), QSettings::IniFormat);
	const QString previousServer = settings.value(QStringLiteral("server"), QString::fromLatin1(kDefaultServer)).toString();
	const QString server = serverUrl_->text().trimmed();
	settings.setValue(QStringLiteral("server"), server);

#ifdef BH_HAVE_LIBSECRET
	bool credentialSaved = true;
	if (token_.isEmpty()) {
		QString clearError;
		credentialSaved = secretServiceClear(server, &clearError);
		if (previousServer != server) {
			QString previousClearError;
			if (!secretServiceClear(previousServer, &previousClearError) && credentialSaved) {
				credentialSaved = false;
				clearError = previousClearError;
			}
		}
		settings.remove(QStringLiteral("credential"));
		if (!credentialSaved && credentialError)
			*credentialError = clearError;
	} else {
		if (previousServer != server)
			secretServiceClear(previousServer, nullptr);
		QString storeError;
		credentialSaved = secretServiceStore(server, token_, &storeError);
		if (credentialSaved) {
			// Marker only; the credential itself lives in Secret Service.
			settings.setValue(QStringLiteral("credential"), QStringLiteral("secret-service"));
		} else {
			// Fail closed: do not put a reversible credential in QSettings.
			settings.remove(QStringLiteral("credential"));
			if (credentialError)
				*credentialError = storeError;
		}
	}
	settings.sync();
	return credentialSaved;
#else
	const QString protectedToken = protectToken(token_);
	if (!token_.isEmpty() && protectedToken.isEmpty()) {
		settings.remove(QStringLiteral("credential"));
		settings.sync();
		if (credentialError)
			*credentialError = QStringLiteral("The operating system credential store was unavailable.");
		return false;
	}
	settings.setValue(QStringLiteral("credential"), protectedToken);
	settings.sync();
	return true;
#endif
}

void BaconsHelperDock::setStatus(const QString &message, bool connected)
{
	status_->setText(message);
	status_->setToolTip(connected ? QStringLiteral("Bacons Helper is reachable and authenticated")
								  : QStringLiteral("Bacons Helper is not currently authenticated"));
}

void BaconsHelperDock::setControlsEnabled(bool enabled)
{
	// A paired credential is scoped to the server it came from. Lock the
	// endpoint while paired so the bearer credential cannot be redirected to a
	// different HTTPS host. Forget the pairing before changing servers.
	serverUrl_->setEnabled(!enabled);
	pairCode_->setEnabled(!enabled);
	pairButton_->setEnabled(!enabled);
	if (!enabled) {
		quotesBusy_ = false;
		quotesReady_ = false;
		quotesOffset_ = 0;
		quotesHasMore_ = false;
		quotesList_->clear();
		quoteText_->clear();
		quoteSpeaker_->clear();
		quotesStatus_->setText(QStringLiteral("Pair OBS to manage channel quotes."));
	} else {
		quotesStatus_->setText(QStringLiteral("Refresh to load channel quotes."));
		if (quotesSelected_)
			loadQuotes(0);
	}
	updateQuoteControls();

	for (auto *toggle : channelToggles_)
		toggle->setEnabled(false);
	for (auto *toggle : eventToggles_)
		toggle->setEnabled(false);
	testEventType_->setEnabled(enabled);
	testEventButton_->setEnabled(enabled);
	historyFilter_->setEnabled(enabled);
	historySearch_->setEnabled(enabled);
	historyRefreshButton_->setEnabled(enabled && !historyRefreshInFlight_);
	commandHistorySearch_->setEnabled(enabled);
	commandHistoryLatest_->setEnabled(enabled && !commandHistoryInFlight_);
	commandHistoryOlder_->setEnabled(enabled && !commandHistoryInFlight_ && !commandHistoryNextBefore_.isEmpty());
	for (auto *button : sourceInstallButtons_)
		button->setEnabled(enabled);
	eventCountdownPanel_->setConnection(enabled, browserSourceUrls_.contains(QStringLiteral("eventCountdown")));
	if (!enabled) {
		countdownOptionsAvailable_ = false;
		countdownOptionsPanel_->setEnabled(false);
		discordOptionsPanel_->setEnabled(false);
	}
	countdownSeconds_->setEnabled(enabled);
	for (auto *button : {countdownStartButton_, countdownCancelButton_, countdownPreset30_,
					 countdownPreset60_, countdownPreset120_, countdownPreset300_})
		button->setEnabled(enabled);
	const QList<QWidget *> liveControls = {
		deathCounterSelect_, deathCounterSetValue_, deathCounterMinusButton_, deathCounterPlusButton_,
		deathCounterSetButton_, deathCounterResetButton_, loyaltyEnabled_, loyaltyCurrency_, loyaltyAmount_,
		loyaltyInterval_, loyaltyTicketCost_, loyaltyMaxTickets_, loyaltyRafflePoints_, loyaltyRaffleDuration_,
		loyaltySaveButton_, giveawayName_, giveawayWinnerCount_, giveawayStartButton_, giveawayPauseButton_,
		giveawayResumeButton_, giveawayEndButton_, giveawayPickButton_, raffleStartButton_, raffleCancelButton_,
		walkOnSelect_, walkOnEnabled_, walkOnOverlay_, walkOnShoutout_, walkOnAnnouncement_, walkOnColor_,
		walkOnSaveButton_, walkOnTestButton_};
	for (QWidget *control : liveControls)
		control->setEnabled(enabled);
	loyaltyEnabled_->setEnabled(false);
	liveControlRestrictions_ = {};
	const QList<QWidget *> overlayControls = {
			 winLossColor_, winLossSize_, winLossGameTitle_, winLossRatio_, winLossWinPercent_,
			 winLossLossPercent_, winLossLastGame_, deathColor_, deathSize_, deathShowTitle_,
			 deathUseCustomText_, deathCustomText_, shotColor_, shotSize_, shotCustomText_,
			 creditsTitlesMode_, creditsShowAvg_, creditsShowBoxArt_, creditsScrollSpeed_,
			 creditsBannerText_, creditsBannerPosition_};
	for (QWidget *control : overlayControls) {
		control->setEnabled(enabled);
	}
	if (enabled)
		deathCustomText_->setEnabled(deathUseCustomText_->isChecked());
	updateDeathCounterSelection();
	updateWalkOnSelection();
	refreshButton_->setEnabled(enabled);
	disconnectButton_->setEnabled(enabled);
}

bool BaconsHelperDock::validateServerUrl()
{
	QUrl url(serverUrl_->text().trimmed());
	if (!url.isValid() || url.scheme().toLower() != QStringLiteral("https") || url.host().isEmpty() ||
		!url.userInfo().isEmpty()) {
		setStatus(QStringLiteral("⚠ Server URL must be a valid HTTPS address without embedded credentials."), false);
		return false;
	}
	serverUrl_->setText(url.adjusted(QUrl::RemovePath | QUrl::RemoveQuery | QUrl::RemoveFragment | QUrl::StripTrailingSlash).toString());
	return true;
}

QUrl BaconsHelperDock::endpoint(const QString &path) const
{
	QUrl base(serverUrl_->text().trimmed());
	base.setPath(path.startsWith('/') ? path : QStringLiteral("/") + path);
	base.setQuery(QString{});
	base.setFragment(QString{});
	return base;
}

QNetworkReply *BaconsHelperDock::sendJson(const QByteArray &method, const QString &path,
					  const QJsonObject &payload, const QUrlQuery *query)
{
	QUrl url = endpoint(path);
	if (query)
		url.setQuery(*query);
	QNetworkRequest request(url);
	request.setTransferTimeout(15000);
	// Never allow an authenticated request to follow a redirect to another
	// origin. This keeps the channel-scoped bearer credential pinned to the
	// server the user paired with.
	request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy);
	request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
	request.setRawHeader("Accept", "application/json");
	request.setRawHeader("User-Agent", "Bacons-Helper-OBS/" BH_OBS_VERSION);
	if (!token_.isEmpty())
		request.setRawHeader("Authorization", QByteArray("Bearer ") + token_.toUtf8());

	const QByteArray body = payload.isEmpty() ? QByteArray() : QJsonDocument(payload).toJson(QJsonDocument::Compact);
	QNetworkReply *reply = nullptr;
	if (method == "GET")
		reply = network_->get(request);
	else if (method == "POST")
		reply = network_->post(request, body);
	else if (method == "PUT")
		reply = network_->put(request, body);
	else
		reply = network_->sendCustomRequest(request, method, body);

	// These endpoints return small JSON documents. Bound unread data, including
	// chunked replies, while the caller waits for finished before parsing.
	constexpr qint64 maxResponseBytes = 1024 * 1024;
	reply->setReadBufferSize(maxResponseBytes + 1);
	connect(reply, &QIODevice::readyRead, reply, [reply] {
		if (reply->bytesAvailable() > 1024 * 1024)
			reply->abort();
	});
	auto *deadline = new QTimer(reply);
	deadline->setSingleShot(true);
	connect(deadline, &QTimer::timeout, reply, &QNetworkReply::abort);
	connect(reply, &QNetworkReply::finished, deadline, &QTimer::stop);
	deadline->start(15000);
	return reply;
}

void BaconsHelperDock::handleAuthFailure(QNetworkReply *reply)
{
	if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 401) {
		token_.clear();
		refreshInFlight_ = false;
		clearHistories();
		browserSourceUrls_.clear();
		saveLocalSettings();
		setControlsEnabled(false);
		channel_->setText(QStringLiteral("Channel: pairing required"));
		setStatus(QStringLiteral("✕ Pairing expired or was revoked. Pair this OBS installation again."), false);
	}
}

void BaconsHelperDock::pair()
{
	if (pairReply_ && !pairReply_->isFinished())
		return;
	if (!validateServerUrl())
		return;
	if (!QSslSocket::supportsSsl()) {
		const auto tlsBackends = QSslSocket::availableBackends();
		const QString available = QStringList(tlsBackends).join(QStringLiteral(", "));
		setStatus(QStringLiteral("✕ HTTPS is unavailable because Qt has no functional TLS backend. "
							 "Available backends: %1. Reinstall the Bacons Helper OBS Companion package so its TLS files are included.")
				  .arg(available.isEmpty() ? QStringLiteral("none") : available), false);
		return;
	}
	const QString code = pairCode_->text().trimmed();
	if (code.isEmpty()) {
		setStatus(QStringLiteral("⚠ Enter the pairing code generated on your Bacons Helper dashboard."), false);
		return;
	}

	setStatus(QStringLiteral("… Pairing with Bacons Helper…"), false);
	QJsonObject payload{{QStringLiteral("code"), code},
						{QStringLiteral("deviceName"), QStringLiteral("OBS Studio %1").arg(QSysInfo::prettyProductName())}};
	auto *reply = sendJson("POST", QStringLiteral("/api/obs-plugin/link"), payload);
	pairReply_ = reply;
	connect(reply, &QNetworkReply::finished, this, [this, reply] {
		const QByteArray responseBody = reply->readAll();
		const QJsonDocument doc = QJsonDocument::fromJson(responseBody);
		if (reply->error() != QNetworkReply::NoError || !doc.object().value(QStringLiteral("ok")).toBool()) {
			const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
			QString serverMessage = doc.object().value(QStringLiteral("error")).toString().trimmed();
			if (serverMessage.isEmpty())
				serverMessage = reply->errorString().trimmed();
			if (serverMessage.isEmpty())
				serverMessage = QStringLiteral("The server returned an invalid response.");

			if (statusCode > 0) {
				setStatus(QStringLiteral("✕ Pairing failed (HTTP %1): %2").arg(statusCode).arg(serverMessage), false);
			} else {
				setStatus(QStringLiteral("✕ Pairing failed: %1").arg(serverMessage), false);
			}
			reply->deleteLater();
			return;
		}
		token_ = doc.object().value(QStringLiteral("token")).toString();
		if (token_.isEmpty()) {
			setStatus(QStringLiteral("✕ Bacons Helper did not return a usable credential."), false);
			reply->deleteLater();
			return;
		}
		pairCode_->clear();
		QString credentialError;
		const bool persisted = saveLocalSettings(&credentialError);
		credentialStorageWarning_ = persisted ? QString() : credentialError;
		setControlsEnabled(true);
		if (persisted)
			setStatus(QStringLiteral("✓ Paired. Loading channel settings…"), true);
		else
			setStatus(QStringLiteral("⚠ Paired for this OBS session, but secure credential storage failed: %1").arg(credentialError), false);
		reply->deleteLater();
		refresh();
		if (commandHistorySelected_)
			refreshCommandHistory();
	});
}

void BaconsHelperDock::disconnectAccount()
{
	// Ask Bacons Helper to revoke this installation before forgetting the local
	// token. The request already owns a copy of the Authorization header, so the
	// local credential can be cleared immediately even if the network is slow.
	QNetworkReply *revokeReply = nullptr;
	const QUrl currentServer(serverUrl_->text().trimmed());
	if (!token_.isEmpty() && currentServer.isValid() &&
		currentServer.scheme().toLower() == QStringLiteral("https") &&
		!currentServer.host().isEmpty() && currentServer.userInfo().isEmpty()) {
		revokeReply = sendJson("DELETE", QStringLiteral("/api/obs-plugin/credential"));
	}

	token_.clear();
	for (auto *timer : overlaySaveTimers_)
		timer->stop();
	// Keep the revocation request alive. Abort other requests only after clearing
	// the session, so the translation panel also rejects their stale callbacks.
	for (auto *reply : network_->findChildren<QNetworkReply *>()) {
		if (reply == revokeReply) continue;
		QObject::disconnect(reply, nullptr, this, nullptr);
		if (!reply->isFinished()) reply->abort();
		reply->deleteLater();
	}
	pairReply_.clear();
	refreshInFlight_ = false;
	clearHistories();
	overlaySettings_.clear();
	dashboardLinks_.clear();
	browserSourceUrls_.clear();
	deathCounters_.clear();
	walkOns_.clear();
	loyaltyState_ = QJsonObject{};
	deathCounterSelect_->clear();
	walkOnSelect_->clear();
	countdownEndTime_ = 0;
	updateCountdownStatus();
	if (sourceStatus_)
		sourceStatus_->setText(QStringLiteral("Pair again to manage Bacons Helper Browser Sources."));
	QString credentialError;
	const bool cleared = saveLocalSettings(&credentialError);
	credentialStorageWarning_ = cleared ? QString() : credentialError;
	setControlsEnabled(false);
	channel_->setText(QStringLiteral("Channel: not paired"));

	if (!revokeReply) {
		setStatus(QStringLiteral("✕ Pairing forgotten locally. The server credential could not be contacted; revoke it from the dashboard if needed."), false);
		return;
	}

	setStatus(QStringLiteral("… Pairing forgotten locally; revoking this OBS credential on Bacons Helper…"), false);
	connect(revokeReply, &QNetworkReply::finished, this, [this, revokeReply, cleared, credentialError] {
		const QByteArray bytes = revokeReply->readAll();
		const QJsonObject response = QJsonDocument::fromJson(bytes).object();
		const bool revoked = revokeReply->error() == QNetworkReply::NoError &&
			response.value(QStringLiteral("ok")).toBool();
		if (revoked && cleared) {
			setStatus(QStringLiteral("✓ Pairing revoked on Bacons Helper and forgotten on this computer."), false);
		} else if (revoked) {
			setStatus(QStringLiteral("⚠ Server pairing was revoked, but local credential cleanup reported: %1").arg(credentialError), false);
		} else {
			setStatus(QStringLiteral("⚠ Pairing was forgotten locally, but server revocation could not be confirmed. Revoke it from the dashboard if needed."), false);
		}
		revokeReply->deleteLater();
	});
}

void BaconsHelperDock::refresh()
{
	if (token_.isEmpty() || !validateServerUrl() || refreshInFlight_)
		return;
	refreshInFlight_ = true;
	refreshEventHistory();
	setStatus(QStringLiteral("… Refreshing Bacons Helper settings…"), true);
	const QString requestToken = token_;
	auto *reply = sendJson("GET", QStringLiteral("/api/obs-plugin/settings"));
	connect(reply, &QNetworkReply::finished, this, [this, reply, requestToken] {
		reply->deleteLater();
		if (token_ != requestToken)
			return;
		refreshInFlight_ = false;
		const QByteArray bytes = reply->readAll();
		if (reply->error() != QNetworkReply::NoError) {
			handleAuthFailure(reply);
			if (!token_.isEmpty())
				setStatus(QStringLiteral("⚠ Unable to refresh. Existing settings remain visible."), false);
			return;
		}
		const QJsonDocument doc = QJsonDocument::fromJson(bytes);
		if (!doc.isObject() || !doc.object().value(QStringLiteral("ok")).toBool()) {
			setStatus(QStringLiteral("⚠ Bacons Helper returned an unexpected response."), false);
			return;
		}
		applySettingsPayload(doc.object());
		refreshStreamControls();
		if (!credentialStorageWarning_.isEmpty()) {
			setStatus(QStringLiteral("⚠ Connected for this OBS session, but the pairing cannot be stored securely: %1")
					  .arg(credentialStorageWarning_), false);
		} else {
			setStatus(QStringLiteral("✓ Connected — settings are synchronized with Bacons Helper."), true);
		}
	});
}

void BaconsHelperDock::refreshEventHistory(bool queueIfBusy)
{
	if (token_.isEmpty() || !validateServerUrl())
		return;
	if (historyRefreshInFlight_) {
		historyRefreshQueued_ = historyRefreshQueued_ || queueIfBusy;
		return;
	}
	historyRefreshInFlight_ = true;
	historyRefreshButton_->setEnabled(false);
	historyStatus_->setText(QStringLiteral("Refreshing recent events…"));

	const QString requestToken = token_;
	auto *reply = sendJson("GET", QStringLiteral("/api/obs-plugin/event-history"));
	connect(reply, &QNetworkReply::finished, this, [this, reply, requestToken] {
		reply->deleteLater();
		if (token_ != requestToken)
			return;
		historyRefreshInFlight_ = false;
		if (historyRefreshQueued_) {
			historyRefreshQueued_ = false;
			QTimer::singleShot(0, this, [this, requestToken] {
				if (token_ == requestToken)
					refreshEventHistory(true);
			});
		}
		historyRefreshButton_->setEnabled(true);
		if (reply->error() != QNetworkReply::NoError) {
			handleAuthFailure(reply);
			if (!token_.isEmpty())
				historyStatus_->setText(QStringLiteral("Could not refresh event history. Showing any previously loaded events."));
			return;
		}

		const QJsonObject response = QJsonDocument::fromJson(reply->readAll()).object();
		const QJsonValue events = response.value(QStringLiteral("events"));
		if (!response.value(QStringLiteral("ok")).toBool() || !events.isArray()) {
			historyStatus_->setText(QStringLiteral("Bacons Helper returned an unexpected event history response."));
			return;
		}
		applyEventHistory(events.toArray());
	});
}

void BaconsHelperDock::refreshCommandHistory(const QString &before)
{
	if (token_.isEmpty() || !validateServerUrl() || commandHistoryInFlight_)
		return;
	commandHistoryInFlight_ = true;
	commandHistoryLatest_->setEnabled(false);
	commandHistoryOlder_->setEnabled(false);
	commandHistoryStatus_->setText(QStringLiteral("Loading command history…"));

	QUrlQuery query;
	if (!before.isEmpty())
		query.addQueryItem(QStringLiteral("before"), before);
	const QString requestToken = token_;
	auto *reply = sendJson("GET", QStringLiteral("/api/obs-plugin/command-history"), {}, &query);
	connect(reply, &QNetworkReply::finished, this, [this, reply, requestToken, before] {
		reply->deleteLater();
		if (token_ != requestToken)
			return;
		commandHistoryInFlight_ = false;
		commandHistoryLatest_->setEnabled(true);
		commandHistoryOlder_->setEnabled(!commandHistoryNextBefore_.isEmpty());
		if (reply->error() != QNetworkReply::NoError) {
			handleAuthFailure(reply);
			if (token_.isEmpty())
				return;
			const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
			const bool missingEndpoint = status == 404 && !QJsonDocument::fromJson(reply->readAll()).isObject();
			commandHistoryStatus_->setText(missingEndpoint
				? QStringLiteral("Update the Bacons Helper server to use Command History in OBS.")
				: QStringLiteral("Could not load command history. Try Latest or Older again."));
			return;
		}

		const QJsonObject response = QJsonDocument::fromJson(reply->readAll()).object();
		const QJsonValue commands = response.value(QStringLiteral("commands"));
		const QJsonValue nextBefore = response.value(QStringLiteral("nextBefore"));
		if (!response.value(QStringLiteral("ok")).toBool() || !commands.isArray() ||
			(!nextBefore.isNull() && !nextBefore.isString())) {
			commandHistoryStatus_->setText(QStringLiteral("Bacons Helper returned an unexpected command history response."));
			return;
		}
		commandHistoryBefore_ = before;
		commandHistoryNextBefore_ = nextBefore.toString();
		commandHistoryOlder_->setEnabled(!commandHistoryNextBefore_.isEmpty());
		applyCommandHistory(commands.toArray());
	});
}

void BaconsHelperDock::applyCommandHistory(const QJsonArray &commands)
{
	commandHistoryTree_->clear();
	commandHistoryOutput_->clear();
	for (const auto &value : commands) {
		const QJsonObject command = value.toObject();
		const QString time = historyTimeText(command.value(QStringLiteral("timestamp")).toString());
		const QString user = command.value(QStringLiteral("user")).toString();
		const QString name = command.value(QStringLiteral("command")).toString();
		const QString alias = command.value(QStringLiteral("alias")).toString();
		const QString output = command.value(QStringLiteral("output")).toString();
		const QString label = alias.isEmpty() ? name : alias;
		auto *item = new QTreeWidgetItem(commandHistoryTree_, {
			time, user.isEmpty() ? QStringLiteral("—") : user,
			label.isEmpty() ? QStringLiteral("—") : label,
			output.isEmpty() ? QStringLiteral("No output recorded") : output.simplified()
		});
		if (!name.isEmpty() && name != label)
			item->setToolTip(2, QStringLiteral("<span>%1</span>").arg(name.toHtmlEscaped()));
		item->setData(0, Qt::UserRole, QStringList{time, user, alias, name, output}.join(QLatin1Char(' ')));
		item->setData(3, Qt::UserRole, output);
	}
	filterCommandHistory();
}

void BaconsHelperDock::filterCommandHistory()
{
	const QString search = commandHistorySearch_->text().trimmed();
	int visible = 0;
	const int count = commandHistoryTree_->topLevelItemCount();
	for (int index = 0; index < count; ++index) {
		auto *item = commandHistoryTree_->topLevelItem(index);
		const bool matches = item->data(0, Qt::UserRole).toString().contains(search, Qt::CaseInsensitive);
		item->setHidden(!matches);
		visible += matches;
	}
	auto *current = commandHistoryTree_->currentItem();
	if (current && current->isHidden()) {
		commandHistoryTree_->setCurrentItem(nullptr);
		commandHistoryTree_->clearSelection();
		commandHistoryOutput_->clear();
	}
	if (token_.isEmpty() || commandHistoryInFlight_)
		return;
	if (count == 0) {
		commandHistoryStatus_->setText(commandHistoryBefore_.isEmpty()
			? QStringLiteral("No command runs found for this channel.")
			: QStringLiteral("No older command runs found."));
		return;
	}
	commandHistoryStatus_->setText(QStringLiteral("%1 of %2 commands on this page · Times shown in your local time")
		.arg(visible).arg(count));
}

void BaconsHelperDock::clearHistories()
{
	historyRefreshInFlight_ = false;
	historyRefreshQueued_ = false;
	historyTree_->clear();
	historySearch_->clear();
	historyStatus_->setText(QStringLiteral("Pair again to load event history."));
	commandHistoryInFlight_ = false;
	commandHistoryBefore_.clear();
	commandHistoryNextBefore_.clear();
	commandHistoryTree_->clear();
	commandHistoryOutput_->clear();
	commandHistorySearch_->clear();
	commandHistoryStatus_->setText(QStringLiteral("Pair again to load command history."));
}

void BaconsHelperDock::applyEventHistory(const QJsonArray &events)
{
	if (!historyTree_)
		return;

	historyTree_->clear();
	const auto eventLabel = [](const QString &eventName) {
		const QMap<QString, QString> labels = {
			{QStringLiteral("follow_bot_ad_removed"), QStringLiteral("Follow-bot Ad")},
			{QStringLiteral("raid"), QStringLiteral("Raid")},
			{QStringLiteral("sub"), QStringLiteral("Subscription")},
			{QStringLiteral("subscription"), QStringLiteral("Subscription")},
			{QStringLiteral("resub"), QStringLiteral("Resub / Milestone")},
			{QStringLiteral("sub_gift"), QStringLiteral("Gift Subscription")},
			{QStringLiteral("community_sub_gift"), QStringLiteral("Community Gift")},
			{QStringLiteral("gift_subscription"), QStringLiteral("Gift Subscription")},
			{QStringLiteral("follow"), QStringLiteral("Follow")},
			{QStringLiteral("cheer"), QStringLiteral("Cheer / Bits")},
			{QStringLiteral("bits_badge_tier"), QStringLiteral("Bits Milestone")},
			{QStringLiteral("redemption"), QStringLiteral("Redemption")},
			{QStringLiteral("donation"), QStringLiteral("Donation")},
			{QStringLiteral("shoutout_receive"), QStringLiteral("Received Shoutout")},
			{QStringLiteral("walk_on"), QStringLiteral("Walk-On")},
			{QStringLiteral("custom_mini_game_winner"), QStringLiteral("Mini-Game Winner")},
			{QStringLiteral("giveaway_winner"), QStringLiteral("Giveaway Winner")},
			{QStringLiteral("auto_live"), QStringLiteral("Auto Live")}
		};
		return labels.value(eventName, eventName.isEmpty() ? QStringLiteral("Event") : eventName);
	};
	const auto categoryFor = [](const QString &eventName) {
		if (eventName == QStringLiteral("follow_bot_ad_removed")) return QStringLiteral("moderation");
		if (eventName == QStringLiteral("raid")) return QStringLiteral("raids");
		if (eventName == QStringLiteral("follow")) return QStringLiteral("follows");
		if (eventName == QStringLiteral("sub") || eventName == QStringLiteral("subscription") ||
			eventName == QStringLiteral("resub") || eventName == QStringLiteral("sub_gift") ||
			eventName == QStringLiteral("community_sub_gift") || eventName == QStringLiteral("gift_subscription"))
			return QStringLiteral("subscriptions");
		if (eventName == QStringLiteral("cheer") || eventName == QStringLiteral("bits_badge_tier") ||
			eventName == QStringLiteral("redemption") ||
			eventName == QStringLiteral("donation") || eventName == QStringLiteral("shoutout_receive") ||
			eventName == QStringLiteral("walk_on") || eventName == QStringLiteral("custom_mini_game_winner") ||
			eventName == QStringLiteral("giveaway_winner"))
			return QStringLiteral("engagement");
		return QStringLiteral("other");
	};

	for (const auto &value : events) {
		const QJsonObject event = value.toObject();
		const QString eventName = event.value(QStringLiteral("eventName")).toString().toLower();
		const QString username = event.value(QStringLiteral("username")).toString();
		const QString title = event.value(QStringLiteral("title")).toString();
		const QString message = event.value(QStringLiteral("message")).toString();
		const QString amount = event.value(QStringLiteral("amount")).toString();
		QString details;
		if (!title.isEmpty()) details += title;
		if (!message.isEmpty()) details += (details.isEmpty() ? QString{} : QStringLiteral(" — ")) + message;
		if (!amount.isEmpty()) details += (details.isEmpty() ? QString{} : QStringLiteral(" • ")) + amount;

		const bool isTest = event.value(QStringLiteral("source")).toString() == QStringLiteral("obs-test");
		const QString label = eventLabel(eventName);
		auto *item = new QTreeWidgetItem(historyTree_);
		item->setText(0, historyTimeText(event.value(QStringLiteral("occurredAt")).toString()));
		item->setText(1, isTest ? QStringLiteral("%1 (test)").arg(label) : label);
		item->setText(2, username.isEmpty() ? QStringLiteral("—") : username);
		item->setText(3, details.isEmpty() ? QStringLiteral("—") : details);
		if (!details.isEmpty())
			item->setToolTip(3, QStringLiteral("<span>%1</span>").arg(details.toHtmlEscaped()));
		item->setData(0, Qt::UserRole, categoryFor(eventName));
		item->setData(0, Qt::UserRole + 1,
			QStringList{eventName, item->text(1), username, title, message, amount}.join(QLatin1Char(' ')).toLower());
	}

	filterEventHistory();
	if (historyStatus_) {
		historyStatus_->setText(events.isEmpty()
			? QStringLiteral("No recent events have been recorded for this channel yet.")
			: QStringLiteral("Loaded %1 recent event(s). History is retained for up to 7 days.").arg(events.size()));
	}
}

void BaconsHelperDock::filterEventHistory()
{
	if (!historyTree_ || !historyFilter_ || !historySearch_)
		return;
	const QString category = historyFilter_->currentData().toString();
	const QString search = historySearch_->text().trimmed().toLower();
	for (int index = 0; index < historyTree_->topLevelItemCount(); ++index) {
		QTreeWidgetItem *item = historyTree_->topLevelItem(index);
		if (!item) continue;
		const QString itemCategory = item->data(0, Qt::UserRole).toString();
		const QString haystack = item->data(0, Qt::UserRole + 1).toString();
		const bool categoryMatches = category == QStringLiteral("all") || itemCategory == category;
		const bool searchMatches = search.isEmpty() || haystack.contains(search);
		item->setHidden(!(categoryMatches && searchMatches));
	}
}

void BaconsHelperDock::applySettingsPayload(const QJsonObject &payload)
{
	applyingState_ = true;
	const QJsonObject channel = payload.value(QStringLiteral("channel")).toObject();
	channel_->setText(QStringLiteral("Channel: %1").arg(channel.value(QStringLiteral("displayName")).toString(channel.value(QStringLiteral("login")).toString())));

	const QJsonObject settings = payload.value(QStringLiteral("settings")).toObject();
	const QJsonObject restrictions = payload.value(QStringLiteral("settingRestrictions")).toObject();
	const QString needsServerUpdate = QStringLiteral("Update Bacons Helper to verify Twitch permissions for this setting.");
	for (auto it = channelToggles_.begin(); it != channelToggles_.end(); ++it) {
		auto *toggle = it.value();
		const QString &key = it.key();
		QString reason = restrictions.value(key).toString();
		if (restrictions.isEmpty() &&
			(key == QStringLiteral("auto_bot_silencer") || key == QStringLiteral("bot_removal_notifications") ||
			 key == QStringLiteral("follower_notifications")))
			reason = needsServerUpdate;
		toggle->setChecked(settings.value(key).toBool());
		toggle->setEnabled(reason.isEmpty() || toggle->isChecked());
		toggle->setToolTip(reason);
		toggle->setAccessibleDescription(reason);
	}

	const QJsonObject streamEvents = payload.value(QStringLiteral("streamEvents")).toObject();
	const QJsonObject events = streamEvents.value(QStringLiteral("events")).toObject();
	for (auto it = eventToggles_.begin(); it != eventToggles_.end(); ++it) {
		it.value()->setChecked(events.value(it.key()).toBool());
		it.value()->setEnabled(true);
		it.value()->setToolTip(QString{});
		it.value()->setAccessibleDescription(QString{});
	}
	for (const auto &value : streamEvents.value(QStringLiteral("definitions")).toArray()) {
		const QJsonObject definition = value.toObject();
		const QString key = definition.value(QStringLiteral("key")).toString();
		auto *toggle = eventToggles_.value(key, nullptr);
		if (!toggle)
			continue;
		const bool disabled = definition.value(QStringLiteral("disabled")).toBool();
		const bool needsUpdate = restrictions.isEmpty() && definition.value(QStringLiteral("requiresModerator")).toBool();
		toggle->setEnabled((!disabled && !needsUpdate) || toggle->isChecked());
		if (disabled || needsUpdate)
			toggle->setToolTip(disabled
				? definition.value(QStringLiteral("unavailableReason")).toString(definition.value(QStringLiteral("description")).toString())
				: needsServerUpdate);
		toggle->setAccessibleDescription(toggle->toolTip());
	}

	overlaySettings_.clear();
	const QJsonObject overlays = payload.value(QStringLiteral("overlays")).toObject();
	const auto readOverlay = [this, &overlays](const QString &key) {
		const QJsonObject settings = overlays.value(key).toObject();
		overlaySettings_.insert(key, settings);
		return settings;
	};
	const QJsonObject winLoss = readOverlay(QStringLiteral("winloss"));
	if (!winLoss.isEmpty()) {
		winLossColor_->setText(winLoss.value(QStringLiteral("color")).toString(QStringLiteral("#AAAAAA")));
		winLossSize_->setValue(winLoss.value(QStringLiteral("size")).toString(QStringLiteral("64")).toInt());
		winLossGameTitle_->setChecked(winLoss.value(QStringLiteral("show_game_title")).toBool());
		winLossRatio_->setChecked(winLoss.value(QStringLiteral("show_ratio")).toBool());
		winLossWinPercent_->setChecked(winLoss.value(QStringLiteral("show_win_percent")).toBool());
		winLossLossPercent_->setChecked(winLoss.value(QStringLiteral("show_loss_percent")).toBool());
		winLossLastGame_->setChecked(winLoss.value(QStringLiteral("show_last_game")).toBool());
	}
	const QJsonObject deaths = readOverlay(QStringLiteral("deathcounter"));
	if (!deaths.isEmpty()) {
		deathColor_->setText(deaths.value(QStringLiteral("color")).toString(QStringLiteral("#AAAAAA")));
		deathSize_->setValue(deaths.value(QStringLiteral("size")).toString(QStringLiteral("64")).toInt());
		deathShowTitle_->setChecked(deaths.value(QStringLiteral("show_title")).toBool());
		deathUseCustomText_->setChecked(deaths.value(QStringLiteral("use_custom_text")).toBool());
		deathCustomText_->setText(deaths.value(QStringLiteral("custom_text")).toString(QStringLiteral("💀 Deaths")));
		deathCustomText_->setEnabled(deathUseCustomText_->isChecked());
	}
	const QJsonObject shots = readOverlay(QStringLiteral("shotcounter"));
	if (!shots.isEmpty()) {
		shotColor_->setText(shots.value(QStringLiteral("color")).toString(QStringLiteral("#AAAAAA")));
		shotSize_->setValue(shots.value(QStringLiteral("size")).toString(QStringLiteral("64")).toInt());
		shotCustomText_->setText(shots.value(QStringLiteral("custom_text")).toString(QStringLiteral("Shots")));
	}
	const QJsonObject credits = readOverlay(QStringLiteral("credits"));
	if (!credits.isEmpty()) {
		const int titlesIndex = creditsTitlesMode_->findData(credits.value(QStringLiteral("titlesMode")).toString(QStringLiteral("latest")));
		creditsTitlesMode_->setCurrentIndex(titlesIndex >= 0 ? titlesIndex : 1);
		creditsShowAvg_->setChecked(credits.value(QStringLiteral("showAvgViewers")).toBool(true));
		creditsShowBoxArt_->setChecked(credits.value(QStringLiteral("showBoxArt")).toBool(true));
		creditsScrollSpeed_->setValue(credits.value(QStringLiteral("scrollSpeedPx")).toInt(40));
		creditsBannerText_->setText(credits.value(QStringLiteral("bannerText")).toString());
		const int bannerIndex = creditsBannerPosition_->findData(credits.value(QStringLiteral("bannerPos")).toString(QStringLiteral("top")));
		creditsBannerPosition_->setCurrentIndex(bannerIndex >= 0 ? bannerIndex : 0);
	}

	const QJsonObject countdown = payload.value(QStringLiteral("countdown")).toObject();
	countdownEndTime_ = qRound64(countdown.value(QStringLiteral("endTime")).toDouble());
	updateCountdownStatus();

	const QJsonObject liveControls = payload.value(QStringLiteral("liveControls")).toObject();
	liveControlRestrictions_ = liveControls.value(QStringLiteral("capabilities")).toObject()
		.value(QStringLiteral("restrictions")).toObject();
	if (liveControlRestrictions_.isEmpty()) {
		liveControlRestrictions_ = {{QStringLiteral("loyalty"), needsServerUpdate},
			{QStringLiteral("shoutout"), needsServerUpdate}, {QStringLiteral("announcement"), needsServerUpdate}};
	}
	loyaltyEnabled_->setToolTip(liveControlRestrictions_.value(QStringLiteral("loyalty")).toString());
	loyaltyEnabled_->setAccessibleDescription(loyaltyEnabled_->toolTip());
	const QString previousDeathCounter = deathCounterSelect_->currentData().toString();
	deathCounters_.clear();
	deathCounterSelect_->clear();
	for (const auto &value : liveControls.value(QStringLiteral("deathCounters")).toArray()) {
		const QJsonObject counter = value.toObject();
		const QString counterId = counter.value(QStringLiteral("counterId")).toString();
		if (counterId.isEmpty())
			continue;
		deathCounters_.insert(counterId, counter);
		deathCounterSelect_->addItem(
			QStringLiteral("%1 — %2").arg(counter.value(QStringLiteral("gameName")).toString(QStringLiteral("Unknown game")))
				.arg(counter.value(QStringLiteral("total")).toInt()),
			counterId);
	}
	const int previousDeathIndex = deathCounterSelect_->findData(previousDeathCounter);
	if (previousDeathIndex >= 0)
		deathCounterSelect_->setCurrentIndex(previousDeathIndex);
	updateDeathCounterSelection();

	applyLoyaltyState(liveControls.value(QStringLiteral("loyalty")).toObject());

	const QString previousWalkOn = walkOnSelect_->currentData().toString();
	walkOns_.clear();
	walkOnSelect_->clear();
	for (const auto &value : liveControls.value(QStringLiteral("walkOns")).toArray()) {
		const QJsonObject walkOn = value.toObject();
		const QString userId = walkOn.value(QStringLiteral("userId")).toString();
		if (userId.isEmpty())
			continue;
		walkOns_.insert(userId, walkOn);
		const QString displayName = walkOn.value(QStringLiteral("displayName")).toString(
			walkOn.value(QStringLiteral("login")).toString(userId));
		walkOnSelect_->addItem(displayName, userId);
	}
	const int previousWalkOnIndex = walkOnSelect_->findData(previousWalkOn);
	if (previousWalkOnIndex >= 0)
		walkOnSelect_->setCurrentIndex(previousWalkOnIndex);
	updateWalkOnSelection();

	browserSourceUrls_.clear();
	const QJsonObject browserSources = payload.value(QStringLiteral("browserSources")).toObject();
	for (auto it = browserSources.begin(); it != browserSources.end(); ++it) {
		const QUrl url(it.value().toString());
		if (url.isValid() && url.scheme() == QStringLiteral("https"))
			browserSourceUrls_.insert(it.key(), url);
	}
	const bool hasEventCountdown = browserSourceUrls_.contains(QStringLiteral("eventCountdown"));
	sourceInstallButtons_.value(QStringLiteral("eventCountdown"))->setEnabled(hasEventCountdown);
	eventCountdownPanel_->setConnection(true, hasEventCountdown);
	if (eventCountdownPanel_->isVisible()) eventCountdownPanel_->loadIfNeeded();
	if (sourceStatus_) {
		sourceStatus_->setText(browserSourceUrls_.isEmpty()
			? QStringLiteral("The server did not provide Browser Source URLs.")
			: QStringLiteral("Browser Source URLs loaded. Existing Bacons Helper sources were synchronized."));
	}
	syncExistingBrowserSources();

	dashboardLinks_.clear();
	const QJsonObject links = payload.value(QStringLiteral("links")).toObject();
	for (auto it = links.begin(); it != links.end(); ++it) {
		const QUrl url(it.value().toString());
		if (url.isValid() && url.scheme() == QStringLiteral("https"))
			dashboardLinks_.insert(it.key(), url);
	}
	applyingState_ = false;
}

void BaconsHelperDock::saveChannelToggle(const QString &key, bool checked)
{
	if (token_.isEmpty())
		return;
	QJsonObject payload{{QStringLiteral("settings"), QJsonObject{{key, checked}}}};
	auto *toggle = channelToggles_.value(key);
	if (!checked && toggle && !toggle->toolTip().isEmpty())
		toggle->setEnabled(false);
	auto *reply = sendJson("PATCH", QStringLiteral("/api/obs-plugin/settings"), payload);
	connect(reply, &QNetworkReply::finished, this, [this, reply, key] {
		if (reply->error() != QNetworkReply::NoError) {
			const QJsonObject response = QJsonDocument::fromJson(reply->readAll()).object();
			handleAuthFailure(reply);
			if (!token_.isEmpty()) {
				setStatus(QStringLiteral("Could not save %1. %2").arg(key,
					response.value(QStringLiteral("error")).toString(reply->errorString())), false);
				refresh();
			}
		} else {
			setStatus(QStringLiteral("✓ Channel setting saved."), true);
		}
		reply->deleteLater();
	});
}

void BaconsHelperDock::saveStreamEvent(const QString &key, bool checked)
{
	if (token_.isEmpty())
		return;
	QJsonObject payload{{QStringLiteral("events"), QJsonObject{{key, checked}}}};
	auto *toggle = eventToggles_.value(key);
	if (!checked && toggle && !toggle->toolTip().isEmpty())
		toggle->setEnabled(false);
	auto *reply = sendJson("PUT", QStringLiteral("/api/obs-plugin/stream-events"), payload);
	connect(reply, &QNetworkReply::finished, this, [this, reply] {
		if (reply->error() != QNetworkReply::NoError) {
			const QJsonObject response = QJsonDocument::fromJson(reply->readAll()).object();
			handleAuthFailure(reply);
			if (!token_.isEmpty()) {
				setStatus(QStringLiteral("Could not save the Stream Event setting. %1")
					.arg(response.value(QStringLiteral("error")).toString(reply->errorString())), false);
				refresh();
			}
		} else {
			setStatus(QStringLiteral("✓ Stream Event setting saved."), true);
		}
		reply->deleteLater();
	});
}

void BaconsHelperDock::testStreamEvent()
{
	if (token_.isEmpty())
		return;
	const QString type = testEventType_->currentData().toString();
	testEventButton_->setEnabled(false);
	auto *reply = sendJson("POST", QStringLiteral("/api/obs-plugin/stream-events/test"),
						   QJsonObject{{QStringLiteral("type"), type}});
	connect(reply, &QNetworkReply::finished, this, [this, reply] {
		const QByteArray bytes = reply->readAll();
		testEventButton_->setEnabled(!token_.isEmpty());
		if (reply->error() != QNetworkReply::NoError) {
			handleAuthFailure(reply);
			if (!token_.isEmpty())
				setStatus(QStringLiteral("⚠ Stream Event test could not be sent."), false);
		} else {
			const QJsonObject response = QJsonDocument::fromJson(bytes).object();
			const int delivered = response.value(QStringLiteral("delivered")).toInt();
			setStatus(QStringLiteral("✓ Test event sent — %1 local overlay client(s) received it.").arg(delivered), true);
			refreshEventHistory(true);
		}
		reply->deleteLater();
	});
}

void BaconsHelperDock::installBrowserSource(const QString &key)
{
	const QUrl url = browserSourceUrls_.value(key);
	if (!url.isValid() || url.scheme() != QStringLiteral("https")) {
		setStatus(QStringLiteral("⚠ Refresh Bacons Helper before installing this Browser Source."), false);
		return;
	}

	const QMap<QString, QString> sourceNames = {
		{QStringLiteral("streamEvents"), QStringLiteral("BH Stream Events")},
		{QStringLiteral("countdown"), QStringLiteral("BH Countdown")},
		{QStringLiteral("eventCountdown"), QStringLiteral("BH Event Countdown")},
		{QStringLiteral("winLoss"), QStringLiteral("BH Win Loss")},
		{QStringLiteral("deathCounter"), QStringLiteral("BH Death Counter")},
		{QStringLiteral("shotCounter"), QStringLiteral("BH Shot Counter")},
		{QStringLiteral("credits"), QStringLiteral("BH Credits")},
	};
	const QString sourceName = sourceNames.value(key);
	if (sourceName.isEmpty())
		return;
	const QByteArray sourceNameUtf8 = sourceName.toUtf8();
	const QByteArray urlUtf8 = url.toString(QUrl::FullyEncoded).toUtf8();
	const bool compact = key == QStringLiteral("winLoss") || key == QStringLiteral("deathCounter") ||
		key == QStringLiteral("shotCounter") || key == QStringLiteral("eventCountdown");
	const int width = compact ? 900 : 1920;
	const int height = compact ? 360 : 1080;

	obs_source_t *sceneSource = obs_frontend_get_current_scene();
	obs_scene_t *scene = sceneSource ? obs_scene_from_source(sceneSource) : nullptr;
	if (!scene) {
		if (sceneSource) obs_source_release(sceneSource);
		setStatus(QStringLiteral("⚠ OBS has no current scene to receive the Browser Source."), false);
		return;
	}

	obs_source_t *source = obs_get_source_by_name(sourceNameUtf8.constData());
	if (source && std::strcmp(obs_source_get_id(source), "browser_source") != 0) {
		obs_source_release(source);
		obs_source_release(sceneSource);
		setStatus(QStringLiteral("⚠ A non-Browser Source named '%1' already exists. Rename it first.").arg(sourceName), false);
		return;
	}

	if (source) {
		obs_data_t *settings = obs_source_get_settings(source);
		obs_data_set_string(settings, "url", urlUtf8.constData());
		obs_data_set_int(settings, "width", width);
		obs_data_set_int(settings, "height", height);
		obs_source_update(source, settings);
		obs_data_release(settings);
	} else {
		obs_data_t *settings = obs_data_create();
		obs_data_set_string(settings, "url", urlUtf8.constData());
		obs_data_set_int(settings, "width", width);
		obs_data_set_int(settings, "height", height);
		source = obs_source_create("browser_source", sourceNameUtf8.constData(), settings, nullptr);
		obs_data_release(settings);
		if (!source) {
			obs_source_release(sceneSource);
			setStatus(QStringLiteral("⚠ OBS Browser Source support is unavailable."), false);
			return;
		}
	}

	if (!obs_scene_find_source(scene, sourceNameUtf8.constData()))
		obs_scene_add(scene, source);
	obs_source_release(source);
	obs_source_release(sceneSource);

	if (sourceStatus_)
		sourceStatus_->setText(QStringLiteral("%1 is installed and synchronized in the current scene.").arg(sourceName));
	setStatus(QStringLiteral("✓ %1 Browser Source installed / updated.").arg(sourceName), true);
}

void BaconsHelperDock::syncExistingBrowserSources()
{
	const QMap<QString, QString> sourceNames = {
		{QStringLiteral("streamEvents"), QStringLiteral("BH Stream Events")},
		{QStringLiteral("countdown"), QStringLiteral("BH Countdown")},
		{QStringLiteral("eventCountdown"), QStringLiteral("BH Event Countdown")},
		{QStringLiteral("winLoss"), QStringLiteral("BH Win Loss")},
		{QStringLiteral("deathCounter"), QStringLiteral("BH Death Counter")},
		{QStringLiteral("shotCounter"), QStringLiteral("BH Shot Counter")},
		{QStringLiteral("credits"), QStringLiteral("BH Credits")},
	};
	for (auto it = browserSourceUrls_.cbegin(); it != browserSourceUrls_.cend(); ++it) {
		const QString sourceName = sourceNames.value(it.key());
		if (sourceName.isEmpty() || !it.value().isValid())
			continue;
		const QByteArray sourceNameUtf8 = sourceName.toUtf8();
		obs_source_t *source = obs_get_source_by_name(sourceNameUtf8.constData());
		if (!source)
			continue;
		if (std::strcmp(obs_source_get_id(source), "browser_source") == 0) {
			obs_data_t *settings = obs_source_get_settings(source);
			const QByteArray urlUtf8 = it.value().toString(QUrl::FullyEncoded).toUtf8();
			obs_data_set_string(settings, "url", urlUtf8.constData());
			obs_source_update(source, settings);
			obs_data_release(settings);
		}
		obs_source_release(source);
	}
}

void BaconsHelperDock::updateDeathCounterSelection()
{
	const QString counterId = deathCounterSelect_ ? deathCounterSelect_->currentData().toString() : QString{};
	const bool available = !token_.isEmpty() && deathCounters_.contains(counterId);
	for (QWidget *control : {static_cast<QWidget *>(deathCounterMinusButton_), static_cast<QWidget *>(deathCounterPlusButton_),
						 static_cast<QWidget *>(deathCounterResetButton_), static_cast<QWidget *>(deathCounterSetValue_),
						 static_cast<QWidget *>(deathCounterSetButton_)})
		control->setEnabled(available);
	if (!available) {
		if (deathCounterValue_)
			deathCounterValue_->setText(deathCounters_.isEmpty()
				? QStringLiteral("No saved death counters were found for this channel.")
				: QStringLiteral("Select a death counter."));
		return;
	}
	const QJsonObject counter = deathCounters_.value(counterId);
	const int total = counter.value(QStringLiteral("total")).toInt();
	deathCounterSetValue_->setValue(total);
	deathCounterValue_->setText(QStringLiteral("%1 — %2 death%3")
		.arg(counter.value(QStringLiteral("gameName")).toString(QStringLiteral("Unknown game")))
		.arg(total)
		.arg(total == 1 ? QString{} : QStringLiteral("s")));
}

void BaconsHelperDock::runDeathCounterAction(const QString &action, int value)
{
	if (token_.isEmpty())
		return;
	const QString counterId = deathCounterSelect_->currentData().toString();
	if (counterId.isEmpty() || !deathCounters_.contains(counterId)) {
		setStatus(QStringLiteral("⚠ Select a death counter first."), false);
		return;
	}
	QJsonObject payload{{QStringLiteral("action"), action}};
	if (action == QStringLiteral("set"))
		payload.insert(QStringLiteral("value"), value);
	const QString encodedId = QString::fromUtf8(QUrl::toPercentEncoding(counterId));
	auto *reply = sendJson("POST", QStringLiteral("/api/obs-plugin/death-counters/%1").arg(encodedId), payload);
	connect(reply, &QNetworkReply::finished, this, [this, reply, counterId] {
		const QByteArray bytes = reply->readAll();
		const QJsonObject response = QJsonDocument::fromJson(bytes).object();
		if (reply->error() != QNetworkReply::NoError || !response.value(QStringLiteral("ok")).toBool()) {
			handleAuthFailure(reply);
			if (!token_.isEmpty())
				setStatus(QStringLiteral("⚠ Death counter update failed: %1")
					.arg(response.value(QStringLiteral("error")).toString(reply->errorString())), false);
			reply->deleteLater();
			return;
		}
		const QJsonObject counter = response.value(QStringLiteral("counter")).toObject();
		deathCounters_.insert(counterId, counter);
		const int index = deathCounterSelect_->findData(counterId);
		if (index >= 0) {
			deathCounterSelect_->setItemText(index, QStringLiteral("%1 — %2")
				.arg(counter.value(QStringLiteral("gameName")).toString(QStringLiteral("Unknown game")))
				.arg(counter.value(QStringLiteral("total")).toInt()));
		}
		updateDeathCounterSelection();
		setStatus(QStringLiteral("✓ Death counter updated."), true);
		reply->deleteLater();
	});
}

void BaconsHelperDock::applyLoyaltyState(const QJsonObject &loyalty)
{
	const bool previousApplying = applyingState_;
	applyingState_ = true;
	loyaltyState_ = loyalty;
	const QJsonObject settings = loyalty.value(QStringLiteral("settings")).toObject();
	loyaltyEnabled_->setChecked(settings.value(QStringLiteral("active")).toBool());
	loyaltyCurrency_->setText(settings.value(QStringLiteral("currencyName")).toString(QStringLiteral("Points")));
	loyaltyAmount_->setValue(settings.value(QStringLiteral("amount")).toInt());
	loyaltyInterval_->setValue(settings.value(QStringLiteral("timerInterval")).toInt(5));
	loyaltyTicketCost_->setValue(settings.value(QStringLiteral("ticketCost")).toInt(1));
	loyaltyMaxTickets_->setValue(settings.value(QStringLiteral("maxTickets")).toInt());
	loyaltyRafflePoints_->setValue(settings.value(QStringLiteral("rafflePoints")).toInt(100));
	loyaltyRaffleDuration_->setValue(settings.value(QStringLiteral("raffleDuration")).toInt(60));
	const QJsonObject summary = loyalty.value(QStringLiteral("summary")).toObject();
	loyaltySummary_->setText(QStringLiteral("%1 users • %2 total %3 • %4 active giveaway participant%5 • %6 ticket%7")
		.arg(summary.value(QStringLiteral("loyaltyUsers")).toInt())
		.arg(summary.value(QStringLiteral("loyaltyPoints")).toDouble(), 0, 'f', 0)
		.arg(settings.value(QStringLiteral("currencyName")).toString(QStringLiteral("Points")))
		.arg(summary.value(QStringLiteral("participants")).toInt())
		.arg(summary.value(QStringLiteral("participants")).toInt() == 1 ? QString{} : QStringLiteral("s"))
		.arg(summary.value(QStringLiteral("tickets")).toDouble(), 0, 'f', 0)
		.arg(summary.value(QStringLiteral("tickets")).toInt() == 1 ? QString{} : QStringLiteral("s")));

	const bool hasGiveaway = !settings.value(QStringLiteral("giveawayId")).isNull() &&
		!settings.value(QStringLiteral("giveawayId")).toString().isEmpty();
	const bool giveawayActive = settings.value(QStringLiteral("giveawayActive")).toBool();
	const QJsonObject raffle = loyalty.value(QStringLiteral("raffle")).toObject();
	const bool raffleRunning = raffle.value(QStringLiteral("running")).toBool();
	QString giveawayText = hasGiveaway
		? QStringLiteral("Giveaway: %1 — %2").arg(settings.value(QStringLiteral("giveawayName")).toString(QStringLiteral("Untitled")),
			giveawayActive ? QStringLiteral("active") : QStringLiteral("paused"))
		: QStringLiteral("No giveaway is configured.");
	if (raffleRunning)
		giveawayText += QStringLiteral(" • Raffle running for %1 %2")
			.arg(raffle.value(QStringLiteral("points")).toInt())
			.arg(settings.value(QStringLiteral("currencyName")).toString(QStringLiteral("Points")));
	const QJsonArray prizes = loyalty.value(QStringLiteral("prizes")).toArray();
	if (!prizes.isEmpty())
		giveawayText += QStringLiteral(" • %1 prize%2 configured").arg(prizes.size()).arg(prizes.size() == 1 ? QString{} : QStringLiteral("s"));
	giveawayStatus_->setText(giveawayText);
	if (hasGiveaway)
		giveawayName_->setText(settings.value(QStringLiteral("giveawayName")).toString());

	const bool connected = !token_.isEmpty();
	const bool loyaltyActive = settings.value(QStringLiteral("active")).toBool();
	const bool canEnableLoyalty = liveControlRestrictions_.value(QStringLiteral("loyalty")).toString().isEmpty();
	loyaltyEnabled_->setEnabled(connected && (canEnableLoyalty || loyaltyActive));
	giveawayStartButton_->setEnabled(connected && loyaltyActive && !hasGiveaway);
	giveawayPauseButton_->setEnabled(connected && hasGiveaway && giveawayActive);
	giveawayResumeButton_->setEnabled(connected && hasGiveaway && !giveawayActive && loyaltyActive);
	giveawayEndButton_->setEnabled(connected && hasGiveaway);
	giveawayPickButton_->setEnabled(connected && hasGiveaway);
	raffleStartButton_->setEnabled(connected && hasGiveaway && giveawayActive && loyaltyActive && !raffleRunning);
	raffleCancelButton_->setEnabled(connected && raffleRunning);
	applyingState_ = previousApplying;
}

void BaconsHelperDock::saveLoyaltySettings()
{
	if (token_.isEmpty())
		return;
	QJsonObject settings{
		{QStringLiteral("currency_name"), loyaltyCurrency_->text().trimmed()},
		{QStringLiteral("amount"), loyaltyAmount_->value()},
		{QStringLiteral("timer_interval"), loyaltyInterval_->value()},
		{QStringLiteral("ticket_cost"), loyaltyTicketCost_->value()},
		{QStringLiteral("max_tickets"), loyaltyMaxTickets_->value()},
		{QStringLiteral("raffle_points"), loyaltyRafflePoints_->value()},
		{QStringLiteral("raffle_duration"), loyaltyRaffleDuration_->value()}};
	auto *reply = sendJson("PUT", QStringLiteral("/api/obs-plugin/loyalty/settings"),
		QJsonObject{{QStringLiteral("settings"), settings}});
	connect(reply, &QNetworkReply::finished, this, [this, reply] {
		const QByteArray bytes = reply->readAll();
		const QJsonObject response = QJsonDocument::fromJson(bytes).object();
		if (reply->error() != QNetworkReply::NoError || !response.value(QStringLiteral("ok")).toBool()) {
			handleAuthFailure(reply);
			if (!token_.isEmpty())
				setStatus(QStringLiteral("⚠ Loyalty settings were not saved: %1")
					.arg(response.value(QStringLiteral("error")).toString(reply->errorString())), false);
		} else {
			applyLoyaltyState(response.value(QStringLiteral("loyalty")).toObject());
			setStatus(QStringLiteral("✓ Loyalty settings saved."), true);
		}
		reply->deleteLater();
	});
}

void BaconsHelperDock::setLoyaltyActive(bool enabled)
{
	if (token_.isEmpty())
		return;
	auto *reply = sendJson("POST", QStringLiteral("/api/obs-plugin/loyalty/active"),
		QJsonObject{{QStringLiteral("enabled"), enabled}});
	connect(reply, &QNetworkReply::finished, this, [this, reply] {
		const QByteArray bytes = reply->readAll();
		const QJsonObject response = QJsonDocument::fromJson(bytes).object();
		if (reply->error() != QNetworkReply::NoError || !response.value(QStringLiteral("ok")).toBool()) {
			handleAuthFailure(reply);
			if (!token_.isEmpty()) {
				setStatus(QStringLiteral("⚠ Loyalty Points state was not changed: %1")
					.arg(response.value(QStringLiteral("error")).toString(reply->errorString())), false);
				applyLoyaltyState(loyaltyState_);
				if (response.value(QStringLiteral("code")).toString() == QStringLiteral("twitch_permission_required"))
					refresh();
			}
		} else {
			applyLoyaltyState(response.value(QStringLiteral("loyalty")).toObject());
			setStatus(QStringLiteral("✓ Loyalty Points state updated."), true);
		}
		reply->deleteLater();
	});
}

void BaconsHelperDock::runGiveawayAction(const QString &action)
{
	if (token_.isEmpty())
		return;
	QJsonObject payload{{QStringLiteral("action"), action}};
	if (action == QStringLiteral("start"))
		payload.insert(QStringLiteral("name"), giveawayName_->text().trimmed());
	else if (action == QStringLiteral("pick-winners"))
		payload.insert(QStringLiteral("count"), giveawayWinnerCount_->value());
	else if (action == QStringLiteral("start-raffle")) {
		payload.insert(QStringLiteral("points"), loyaltyRafflePoints_->value());
		payload.insert(QStringLiteral("duration"), loyaltyRaffleDuration_->value());
	}
	auto *reply = sendJson("POST", QStringLiteral("/api/obs-plugin/giveaway/action"), payload);
	connect(reply, &QNetworkReply::finished, this, [this, reply, action] {
		const QByteArray bytes = reply->readAll();
		const QJsonObject response = QJsonDocument::fromJson(bytes).object();
		if (reply->error() != QNetworkReply::NoError || !response.value(QStringLiteral("ok")).toBool()) {
			handleAuthFailure(reply);
			if (!token_.isEmpty())
				setStatus(QStringLiteral("⚠ Giveaway action failed: %1")
					.arg(response.value(QStringLiteral("error")).toString(reply->errorString())), false);
			reply->deleteLater();
			return;
		}
		applyLoyaltyState(response.value(QStringLiteral("loyalty")).toObject());
		const QJsonArray winners = response.value(QStringLiteral("winners")).toArray();
		if (!winners.isEmpty()) {
			QStringList names;
			for (const auto &value : winners) {
				const QJsonObject winner = value.toObject();
				names << winner.value(QStringLiteral("user_name")).toString(
					winner.value(QStringLiteral("user_login")).toString(QStringLiteral("Unknown")));
			}
			setStatus(QStringLiteral("✓ Winner%1: %2").arg(winners.size() == 1 ? QString{} : QStringLiteral("s"), names.join(QStringLiteral(", "))), true);
		} else {
			setStatus(QStringLiteral("✓ Giveaway action completed: %1").arg(action), true);
		}
		reply->deleteLater();
	});
}

void BaconsHelperDock::updateWalkOnSelection()
{
	const QString userId = walkOnSelect_ ? walkOnSelect_->currentData().toString() : QString{};
	const bool available = !token_.isEmpty() && walkOns_.contains(userId);
	for (QWidget *control : {static_cast<QWidget *>(walkOnEnabled_), static_cast<QWidget *>(walkOnOverlay_),
						 static_cast<QWidget *>(walkOnColor_), static_cast<QWidget *>(walkOnSaveButton_),
						 static_cast<QWidget *>(walkOnTestButton_)})
		control->setEnabled(available);
	walkOnShoutout_->setEnabled(false);
	walkOnAnnouncement_->setEnabled(false);
	if (!available) {
		walkOnSummary_->setText(walkOns_.isEmpty()
			? QStringLiteral("No Walk-On users are configured for this channel.")
			: QStringLiteral("Select a Walk-On user."));
		return;
	}
	const bool previousApplying = applyingState_;
	applyingState_ = true;
	const QJsonObject walkOn = walkOns_.value(userId);
	walkOnEnabled_->setChecked(walkOn.value(QStringLiteral("enabled")).toBool(true));
	walkOnOverlay_->setChecked(walkOn.value(QStringLiteral("overlayEnabled")).toBool(true));
	walkOnShoutout_->setChecked(walkOn.value(QStringLiteral("shoutout")).toBool());
	walkOnAnnouncement_->setChecked(walkOn.value(QStringLiteral("announcement")).toBool());
	const QString shoutoutRestriction = liveControlRestrictions_.value(QStringLiteral("shoutout")).toString();
	const QString announcementRestriction = liveControlRestrictions_.value(QStringLiteral("announcement")).toString();
	walkOnShoutout_->setEnabled(shoutoutRestriction.isEmpty() || walkOnShoutout_->isChecked());
	walkOnAnnouncement_->setEnabled(announcementRestriction.isEmpty() || walkOnAnnouncement_->isChecked());
	walkOnShoutout_->setToolTip(shoutoutRestriction);
	walkOnAnnouncement_->setToolTip(announcementRestriction);
	const int colorIndex = walkOnColor_->findData(walkOn.value(QStringLiteral("announcementColor")).toString(QStringLiteral("primary")));
	walkOnColor_->setCurrentIndex(colorIndex >= 0 ? colorIndex : 0);
	QString summary = QStringLiteral("@%1 • %2 message%3")
		.arg(walkOn.value(QStringLiteral("login")).toString())
		.arg(walkOn.value(QStringLiteral("messageCount")).toInt())
		.arg(walkOn.value(QStringLiteral("messageCount")).toInt() == 1 ? QString{} : QStringLiteral("s"));
	if (walkOn.value(QStringLiteral("audioConfigured")).toBool())
		summary += QStringLiteral(" • audio configured");
	const QString preview = walkOn.value(QStringLiteral("previewMessage")).toString();
	if (!preview.isEmpty())
		summary += QStringLiteral("\nPreview: %1").arg(preview);
	if (!shoutoutRestriction.isEmpty())
		summary += QStringLiteral("\nShoutouts: %1").arg(shoutoutRestriction);
	if (!announcementRestriction.isEmpty() && announcementRestriction != shoutoutRestriction)
		summary += QStringLiteral("\nChat announcements: %1").arg(announcementRestriction);
	walkOnSummary_->setText(summary);
	applyingState_ = previousApplying;
}

void BaconsHelperDock::saveWalkOnSettings()
{
	if (token_.isEmpty())
		return;
	const QString userId = walkOnSelect_->currentData().toString();
	if (userId.isEmpty() || !walkOns_.contains(userId)) {
		setStatus(QStringLiteral("⚠ Select a Walk-On user first."), false);
		return;
	}
	QJsonObject settings{
		{QStringLiteral("enabled"), walkOnEnabled_->isChecked()},
		{QStringLiteral("overlayEnabled"), walkOnOverlay_->isChecked()},
		{QStringLiteral("shoutout"), walkOnShoutout_->isChecked()},
		{QStringLiteral("announcement"), walkOnAnnouncement_->isChecked()},
		{QStringLiteral("announcementColor"), walkOnColor_->currentData().toString()}};
	const QString encodedId = QString::fromUtf8(QUrl::toPercentEncoding(userId));
	auto *reply = sendJson("PUT", QStringLiteral("/api/obs-plugin/walk-ons/%1").arg(encodedId),
		QJsonObject{{QStringLiteral("settings"), settings}});
	connect(reply, &QNetworkReply::finished, this, [this, reply, userId] {
		const QByteArray bytes = reply->readAll();
		const QJsonObject response = QJsonDocument::fromJson(bytes).object();
		if (reply->error() != QNetworkReply::NoError || !response.value(QStringLiteral("ok")).toBool()) {
			handleAuthFailure(reply);
			if (!token_.isEmpty())
				setStatus(QStringLiteral("⚠ Walk-On settings were not saved: %1")
					.arg(response.value(QStringLiteral("error")).toString(reply->errorString())), false);
			if (!token_.isEmpty() &&
				response.value(QStringLiteral("code")).toString() == QStringLiteral("twitch_permission_required"))
				refresh();
			reply->deleteLater();
			return;
		}
		walkOns_.clear();
		const QString selectedId = userId;
		walkOnSelect_->clear();
		for (const auto &value : response.value(QStringLiteral("walkOns")).toArray()) {
			const QJsonObject walkOn = value.toObject();
			const QString id = walkOn.value(QStringLiteral("userId")).toString();
			if (id.isEmpty())
				continue;
			walkOns_.insert(id, walkOn);
			walkOnSelect_->addItem(walkOn.value(QStringLiteral("displayName")).toString(
				walkOn.value(QStringLiteral("login")).toString(id)), id);
		}
		const int index = walkOnSelect_->findData(selectedId);
		if (index >= 0)
			walkOnSelect_->setCurrentIndex(index);
		updateWalkOnSelection();
		setStatus(QStringLiteral("✓ Walk-On settings saved."), true);
		reply->deleteLater();
	});
}

void BaconsHelperDock::testWalkOn()
{
	if (token_.isEmpty())
		return;
	const QString userId = walkOnSelect_->currentData().toString();
	if (userId.isEmpty() || !walkOns_.contains(userId)) {
		setStatus(QStringLiteral("⚠ Select a Walk-On user first."), false);
		return;
	}
	const QString encodedId = QString::fromUtf8(QUrl::toPercentEncoding(userId));
	auto *reply = sendJson("POST", QStringLiteral("/api/obs-plugin/walk-ons/%1/test").arg(encodedId));
	connect(reply, &QNetworkReply::finished, this, [this, reply] {
		const QByteArray bytes = reply->readAll();
		const QJsonObject response = QJsonDocument::fromJson(bytes).object();
		if (reply->error() != QNetworkReply::NoError || !response.value(QStringLiteral("ok")).toBool()) {
			handleAuthFailure(reply);
			if (!token_.isEmpty())
				setStatus(QStringLiteral("⚠ Walk-On preview failed: %1")
					.arg(response.value(QStringLiteral("error")).toString(reply->errorString())), false);
		} else {
			setStatus(QStringLiteral("✓ Walk-On preview sent to %1 local overlay client(s).")
				.arg(response.value(QStringLiteral("delivered")).toInt()), true);
		}
		reply->deleteLater();
	});
}


void BaconsHelperDock::saveOverlaySettings(const QString &key)
{
	if (applyingState_ || token_.isEmpty()) return;
	auto *timer = overlaySaveTimers_.value(key, nullptr);
	if (!timer) {
		timer = new QTimer(this);
		timer->setSingleShot(true);
		overlaySaveTimers_.insert(key, timer);
		connect(timer, &QTimer::timeout, this, [this, key] { submitOverlaySettings(key); });
	}
	// Spin-box and checkbox bursts share one timer per overlay and save the latest UI values.
	timer->start(300);
}

void BaconsHelperDock::submitOverlaySettings(const QString &key)
{
	if (token_.isEmpty())
		return;

	QJsonObject settings = overlaySettings_.value(key);
	if (key == QStringLiteral("winloss")) {
		settings.insert(QStringLiteral("color"), winLossColor_->text());
		settings.insert(QStringLiteral("size"), QString::number(winLossSize_->value()));
		settings.insert(QStringLiteral("show_game_title"), winLossGameTitle_->isChecked());
		settings.insert(QStringLiteral("show_ratio"), winLossRatio_->isChecked());
		settings.insert(QStringLiteral("show_win_percent"), winLossWinPercent_->isChecked());
		settings.insert(QStringLiteral("show_loss_percent"), winLossLossPercent_->isChecked());
		settings.insert(QStringLiteral("show_last_game"), winLossLastGame_->isChecked());
	} else if (key == QStringLiteral("deathcounter")) {
		settings.insert(QStringLiteral("color"), deathColor_->text());
		settings.insert(QStringLiteral("size"), QString::number(deathSize_->value()));
		settings.insert(QStringLiteral("show_title"), deathShowTitle_->isChecked());
		settings.insert(QStringLiteral("use_custom_text"), deathUseCustomText_->isChecked());
		settings.insert(QStringLiteral("custom_text"), deathCustomText_->text());
	} else if (key == QStringLiteral("shotcounter")) {
		settings.insert(QStringLiteral("color"), shotColor_->text());
		settings.insert(QStringLiteral("size"), QString::number(shotSize_->value()));
		settings.insert(QStringLiteral("custom_text"), shotCustomText_->text());
	} else if (key == QStringLiteral("credits")) {
		settings.insert(QStringLiteral("titlesMode"), creditsTitlesMode_->currentData().toString());
		settings.insert(QStringLiteral("showAvgViewers"), creditsShowAvg_->isChecked());
		settings.insert(QStringLiteral("showBoxArt"), creditsShowBoxArt_->isChecked());
		settings.insert(QStringLiteral("scrollSpeedPx"), creditsScrollSpeed_->value());
		settings.insert(QStringLiteral("bannerText"), creditsBannerText_->text());
		settings.insert(QStringLiteral("bannerPos"), creditsBannerPosition_->currentData().toString());
	} else {
		return;
	}

	auto *reply = sendJson("PUT", QStringLiteral("/api/obs-plugin/overlays/%1").arg(key),
						   QJsonObject{{QStringLiteral("settings"), settings}});
	connect(reply, &QNetworkReply::finished, this, [this, reply, key] {
		const QByteArray bytes = reply->readAll();
		if (reply->error() != QNetworkReply::NoError) {
			handleAuthFailure(reply);
			if (!token_.isEmpty()) {
				setStatus(QStringLiteral("⚠ Overlay setting was not saved; refreshing."), false);
				refresh();
			}
		} else {
			const QJsonObject response = QJsonDocument::fromJson(bytes).object();
			if (response.value(QStringLiteral("ok")).toBool()) {
				overlaySettings_.insert(key, response.value(QStringLiteral("settings")).toObject());
				setStatus(QStringLiteral("✓ %1 overlay settings saved.").arg(key), true);
				refresh();
			} else {
				setStatus(QStringLiteral("⚠ Bacons Helper rejected the overlay setting."), false);
			}
		}
		reply->deleteLater();
	});
}

void BaconsHelperDock::updateCountdownStatus()
{
	if (countdownEndTime_ <= 0) {
		countdownStatus_->setText(QStringLiteral("Countdown: inactive"));
		return;
	}
	const qint64 remainingMs = countdownEndTime_ - QDateTime::currentMSecsSinceEpoch();
	if (remainingMs <= 0) {
		countdownEndTime_ = 0;
		countdownStatus_->setText(QStringLiteral("Countdown: complete"));
		return;
	}
	const qint64 remaining = qMax<qint64>(1, (remainingMs + 999) / 1000);
	const qint64 minutes = remaining / 60;
	const qint64 seconds = remaining % 60;
	if (minutes > 0) {
		countdownStatus_->setText(QStringLiteral("Countdown: %1:%2 remaining")
							 .arg(minutes)
							 .arg(seconds, 2, 10, QLatin1Char('0')));
	} else {
		countdownStatus_->setText(QStringLiteral("Countdown: %1 seconds remaining").arg(seconds));
	}
}

void BaconsHelperDock::startCountdown()
{
	if (token_.isEmpty())
		return;
	if (countdownOptionsAvailable_ && countdownInterval_->value() > 0 && countdownInterval_->value() < 5) {
		setStatus(QStringLiteral("Choose Automatic or an interval of at least 5 seconds."), false);
		return;
	}
	QJsonObject payload{{QStringLiteral("durationSeconds"), countdownSeconds_->value()}};
	if (countdownOptionsAvailable_)
		payload.insert(QStringLiteral("chatOptions"), countdownChatOptions());
	auto *reply = sendJson("POST", QStringLiteral("/api/obs-plugin/countdown"), payload);
	connect(reply, &QNetworkReply::finished, this, [this, reply] {
		const QByteArray bytes = reply->readAll();
		if (reply->error() != QNetworkReply::NoError) {
			handleAuthFailure(reply);
			if (!token_.isEmpty())
				setStatus(QStringLiteral("⚠ Countdown could not be started."), false);
		} else {
			const QJsonObject response = QJsonDocument::fromJson(bytes).object();
			countdownEndTime_ = qRound64(response.value(QStringLiteral("endTime")).toDouble());
			if (countdownEndTime_ <= QDateTime::currentMSecsSinceEpoch())
				countdownEndTime_ = QDateTime::currentMSecsSinceEpoch() + (countdownSeconds_->value() * 1000LL);
			updateCountdownStatus();
			setStatus(QStringLiteral("✓ Countdown started."), true);
		}
		reply->deleteLater();
	});
}

void BaconsHelperDock::startCountdownPreset(int seconds)
{
	countdownSeconds_->setValue(seconds);
	startCountdown();
}

void BaconsHelperDock::cancelCountdown()
{
	if (token_.isEmpty())
		return;
	auto *reply = sendJson("DELETE", QStringLiteral("/api/obs-plugin/countdown"));
	connect(reply, &QNetworkReply::finished, this, [this, reply] {
		if (reply->error() != QNetworkReply::NoError) {
			handleAuthFailure(reply);
			if (!token_.isEmpty())
				setStatus(QStringLiteral("⚠ Countdown could not be cancelled."), false);
		} else {
			countdownEndTime_ = 0;
			updateCountdownStatus();
			setStatus(QStringLiteral("✓ Countdown cancelled."), true);
		}
		reply->deleteLater();
	});
}

void BaconsHelperDock::openDashboardLink(const QString &key)
{
	const QUrl url = dashboardLinks_.value(key);
	if (!url.isValid()) {
		setStatus(QStringLiteral("⚠ Refresh first so the dashboard link can be loaded safely."), false);
		return;
	}
	QDesktopServices::openUrl(url);
}

QJsonObject BaconsHelperDock::countdownChatOptions() const
{
	QJsonObject options;
	for (auto it = countdownChatToggles_.cbegin(); it != countdownChatToggles_.cend(); ++it)
		options.insert(it.key(), it.value()->isChecked());
	options.insert(QStringLiteral("intervalSeconds"), countdownInterval_->value());
	return options;
}

void BaconsHelperDock::buildQuotesTab(QTabWidget *tabs)
{
	quotesTab_ = new QWidget();
	auto *layout = new QVBoxLayout(quotesTab_);
	auto *pages = new QHBoxLayout();
	quotesRefresh_ = new QPushButton(QStringLiteral("Refresh"));
	quotesPrevious_ = new QPushButton(QStringLiteral("Previous"));
	quotesNext_ = new QPushButton(QStringLiteral("Next"));
	for (auto *button : {quotesRefresh_, quotesPrevious_, quotesNext_})
		pages->addWidget(button);
	layout->addLayout(pages);

	quotesList_ = new QTreeWidget();
	quotesList_->setAccessibleName(QStringLiteral("Channel quotes"));
	quotesList_->setHeaderLabels({QStringLiteral("#"), QStringLiteral("Speaker"), QStringLiteral("Quote")});
	quotesList_->setRootIsDecorated(false);
	quotesList_->setColumnWidth(0, 52);
	layout->addWidget(quotesList_, 1);

	auto *form = new QFormLayout();
	quoteText_ = new QPlainTextEdit();
	quoteText_->setMaximumHeight(90);
	quoteSpeaker_ = new QLineEdit();
	quoteSpeaker_->setMaxLength(26);
	form->addRow(QStringLiteral("Quote text"), quoteText_);
	form->addRow(QStringLiteral("Twitch login"), quoteSpeaker_);
	layout->addLayout(form);

	auto *actions = new QHBoxLayout();
	quoteNew_ = new QPushButton(QStringLiteral("New"));
	quoteSave_ = new QPushButton();
	quoteRemove_ = new QPushButton(QStringLiteral("Remove"));
	for (auto *button : {quoteNew_, quoteSave_, quoteRemove_})
		actions->addWidget(button);
	layout->addLayout(actions);
	quotesStatus_ = new QLabel();
	quotesStatus_->setTextFormat(Qt::PlainText);
	quotesStatus_->setWordWrap(true);
	layout->addWidget(quotesStatus_);

	connect(quotesRefresh_, &QPushButton::clicked, this, [this] { loadQuotes(0); });
	connect(quotesPrevious_, &QPushButton::clicked, this, [this] { loadQuotes(qMax(0, quotesOffset_ - 50)); });
	connect(quotesNext_, &QPushButton::clicked, this, [this] { loadQuotes(quotesOffset_ + 50); });
	connect(quoteNew_, &QPushButton::clicked, this, [this] {
		quotesList_->setCurrentItem(nullptr);
		quoteText_->clear();
		quoteSpeaker_->clear();
		quoteText_->setFocus();
	});
	connect(quoteSave_, &QPushButton::clicked, this, [this] { saveQuote(!quotesList_->currentItem()); });
	connect(quoteRemove_, &QPushButton::clicked, this, &BaconsHelperDock::removeQuote);
	connect(quotesList_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *item) {
		quoteText_->setPlainText(item ? item->text(2) : QString{});
		quoteSpeaker_->clear();
		updateQuoteControls();
	});
	tabs->addTab(quotesTab_, QStringLiteral("Quotes"));
}

void BaconsHelperDock::updateQuoteControls()
{
	const bool available = !token_.isEmpty() && !quotesBusy_;
	const bool editable = available && quotesReady_;
	const bool selected = quotesList_->currentItem() != nullptr;
	quotesRefresh_->setEnabled(available);
	quotesPrevious_->setEnabled(editable && quotesOffset_ > 0);
	quotesNext_->setEnabled(editable && quotesHasMore_);
	quotesList_->setEnabled(editable);
	quoteText_->setEnabled(editable);
	quoteSpeaker_->setEnabled(editable);
	quoteNew_->setEnabled(editable && selected);
	quoteSave_->setEnabled(editable);
	quoteRemove_->setEnabled(editable && selected);
	quoteSave_->setText(selected ? QStringLiteral("Save Changes") : QStringLiteral("Add Quote"));
	quoteSpeaker_->setPlaceholderText(selected ? QStringLiteral("Leave blank to keep the current speaker")
						   : QStringLiteral("Leave blank to use the channel owner"));
}

void BaconsHelperDock::requestQuotes(const QByteArray &method, const QString &path, const QJsonObject &payload,
				    const QUrlQuery *query, const std::function<void(const QJsonObject &)> &success)
{
	if (token_.isEmpty() || quotesBusy_)
		return;
	quotesBusy_ = true;
	updateQuoteControls();
	const QString requestToken = token_;
	auto *reply = sendJson(method, path, payload, query);
	connect(reply, &QNetworkReply::finished, this, [this, reply, requestToken, success] {
		reply->deleteLater();
		if (token_ != requestToken)
			return;
		quotesBusy_ = false;
		const auto response = QJsonDocument::fromJson(reply->readAll()).object();
		if (reply->error() == QNetworkReply::NoError && response.value(QStringLiteral("ok")).toBool()) {
			success(response);
		} else {
			handleAuthFailure(reply);
			if (!token_.isEmpty()) {
				const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
				const QString fallback = status == 404
					? QStringLiteral("Install the Quotes API update on Bacons Helper, then refresh.")
					: QStringLiteral("Quote request failed. Refresh and try again.");
				quotesStatus_->setText(response.value(QStringLiteral("error")).toString(fallback));
			}
		}
		updateQuoteControls();
	});
}

void BaconsHelperDock::loadQuotes(int offset, const QString &notice)
{
	QUrlQuery query;
	query.addQueryItem(QStringLiteral("offset"), QString::number(offset));
	requestQuotes("GET", QStringLiteral("/api/obs-plugin/quotes"), {}, &query,
		      [this, offset, notice](const QJsonObject &response) {
		const auto rows = response.value(QStringLiteral("quotes")).toArray();
		if (rows.isEmpty() && offset > 0) {
			loadQuotes(qMax(0, offset - 50), notice);
			return;
		}
		quotesList_->clear();
		quoteText_->clear();
		quoteSpeaker_->clear();
		for (const auto &value : rows) {
			const auto quote = value.toObject();
			const QString number = quote.value(QStringLiteral("number")).toString();
			QString speaker = quote.value(QStringLiteral("speaker")).toString();
			if (quote.value(QStringLiteral("disabled")).toBool())
				speaker += QStringLiteral(" (disabled)");
			auto *item = new QTreeWidgetItem({number, speaker, quote.value(QStringLiteral("text")).toString()});
			item->setData(0, Qt::UserRole, quote.value(QStringLiteral("revision")).toString());
			quotesList_->addTopLevelItem(item);
		}
		quotesOffset_ = offset;
		quotesHasMore_ = response.value(QStringLiteral("hasMore")).toBool();
		quotesReady_ = true;
		quotesStatus_->setText(!notice.isEmpty() ? notice : rows.isEmpty()
			? QStringLiteral("No quotes saved yet.")
			: QStringLiteral("Showing quotes %1–%2. Select one to edit or remove.")
				  .arg(offset + 1).arg(offset + static_cast<int>(rows.size())));
	});
}

void BaconsHelperDock::saveQuote(bool adding)
{
	const QString text = quoteText_->toPlainText().trimmed();
	if (text.isEmpty() || text.size() > 500) {
		quotesStatus_->setText(QStringLiteral("Enter a quote between 1 and 500 characters."));
		return;
	}

	QJsonObject payload{{QStringLiteral("text"), text},
			    {QStringLiteral("speaker"), quoteSpeaker_->text().trimmed()}};
	QString path = QStringLiteral("/api/obs-plugin/quotes");
	if (!adding) {
		const auto *item = quotesList_->currentItem();
		if (!item)
			return;
		path += QStringLiteral("/") + item->text(0);
		payload.insert(QStringLiteral("revision"), item->data(0, Qt::UserRole).toString());
	}
	requestQuotes(adding ? "POST" : "PATCH", path, payload, nullptr, [this, adding](const QJsonObject &response) {
		const QString number = response.value(QStringLiteral("number")).toString();
		const QString message = adding ? QStringLiteral("Quote #%1 added.") : QStringLiteral("Quote #%1 saved.");
		const QString notice = response.value(QStringLiteral("warning")).toString(message.arg(number));
		quotesReady_ = false;
		quotesStatus_->setText(notice);
		loadQuotes(adding ? 0 : quotesOffset_, notice);
	});
}

void BaconsHelperDock::removeQuote()
{
	const auto *item = quotesList_->currentItem();
	if (!item)
		return;
	const QString number = item->text(0);
	const QString revision = item->data(0, Qt::UserRole).toString();
	const QString requestToken = token_;
	if (QMessageBox::question(this, QStringLiteral("Remove Quote"),
				  QStringLiteral("Permanently remove quote #%1?").arg(number),
				  QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes ||
	    token_ != requestToken)
		return;
	requestQuotes("DELETE", QStringLiteral("/api/obs-plugin/quotes/%1").arg(number),
		      {{QStringLiteral("revision"), revision}}, nullptr, [this, number](const QJsonObject &response) {
		const QString notice = response.value(QStringLiteral("warning")).toString(
			QStringLiteral("Quote #%1 removed.").arg(number));
		quotesReady_ = false;
		quotesStatus_->setText(notice);
		loadQuotes(quotesOffset_, notice);
	});
}

void BaconsHelperDock::streamControlRequest(const QByteArray &method, const QString &path,
	const QJsonObject &payload, const std::function<void(const QJsonObject &)> &onSuccess)
{
	if (token_.isEmpty()) return;
	const bool mutation = method != "GET";
	QWidget *panel = path.contains(QStringLiteral("countdown")) ? countdownOptionsPanel_ : discordOptionsPanel_;
	if (mutation) panel->setEnabled(false);
	const QString requestToken = token_;
	auto *reply = sendJson(method, path, payload);
	connect(reply, &QNetworkReply::finished, this, [this, reply, requestToken, onSuccess, path, mutation, panel] {
		reply->deleteLater();
		if (token_ != requestToken) return;
		if (mutation) panel->setEnabled(true);
		const QJsonObject response = QJsonDocument::fromJson(reply->readAll()).object();
		if (reply->error() != QNetworkReply::NoError || !response.value(QStringLiteral("ok")).toBool()) {
			handleAuthFailure(reply);
			const bool countdown = path.contains(QStringLiteral("countdown"));
			const QString error = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 404 && !mutation
				? QStringLiteral("Install the companion API update on Bacons Helper, then Refresh.")
				: response.value(QStringLiteral("error")).toString(QStringLiteral("Request failed. Refresh and try again."));
			(countdown ? countdownOptionsStatus_ : discordStatus_)->setText(error);
			if (!token_.isEmpty()) setStatus(error, false);
			return;
		}
		onSuccess(response);
	});
}

void BaconsHelperDock::requestEventCountdown(const QJsonObject &payload)
{
	if (token_.isEmpty()) {
		eventCountdownPanel_->setConnection(false);
		return;
	}
	const QString requestToken = token_;
	auto *reply = sendJson(payload.isEmpty() ? "GET" : "PUT", QStringLiteral("/api/obs-plugin/event-countdown"), payload);
	connect(reply, &QNetworkReply::finished, this, [this, reply, requestToken] {
		reply->deleteLater();
		if (token_ != requestToken) return;
		const auto response = QJsonDocument::fromJson(reply->readAll()).object();
		if (reply->error() != QNetworkReply::NoError || !response.value(QStringLiteral("ok")).toBool()) {
			handleAuthFailure(reply);
			if (token_.isEmpty()) return;
			const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
			const auto message = response.value(QStringLiteral("error")).toString(status == 404
				? QStringLiteral("Update Bacons Helper to enable the Event Countdown API.")
				: QStringLiteral("Unable to load or save the Event Countdown."));
			eventCountdownPanel_->finish({}, message);
			return;
		}
		eventCountdownPanel_->finish(response, {});
	});
}

void BaconsHelperDock::refreshStreamControls(bool includeCountdown)
{
	discordOptionsPanel_->setEnabled(false);
	if (includeCountdown) {
		countdownOptionsAvailable_ = false;
		countdownOptionsPanel_->setEnabled(false);
		streamControlRequest("GET", QStringLiteral("/api/obs-plugin/countdown/settings"), {}, [this](const QJsonObject &response) {
			const QJsonObject options = response.value(QStringLiteral("settings")).toObject();
			for (auto it = countdownChatToggles_.cbegin(); it != countdownChatToggles_.cend(); ++it)
				it.value()->setChecked(options.value(it.key()).toBool(true));
			countdownInterval_->setValue(options.value(QStringLiteral("intervalSeconds")).toInt());
			countdownOptionsAvailable_ = true;
			countdownOptionsPanel_->setEnabled(true);
			countdownOptionsStatus_->setText(QStringLiteral("Saved chat defaults loaded. Changes apply to your next countdown."));
		});
	}
	streamControlRequest("GET", QStringLiteral("/api/obs-plugin/discord-streams"), {}, [this](const QJsonObject &response) {
		const QJsonObject settings = response.value(QStringLiteral("settings")).toObject();
		for (auto it = discordToggles_.cbegin(); it != discordToggles_.cend(); ++it)
			it.value()->setChecked(settings.value(it.key()).toBool());
		discordRefresh_->setCurrentIndex(discordRefresh_->findData(settings.value(QStringLiteral("refreshMinutes")).toInt(10)));
		const QString selected = discordStreamer_->currentData().toString();
		discordStreamer_->clear();
		for (const auto &value : response.value(QStringLiteral("entries")).toArray()) {
			const QJsonObject entry = value.toObject();
			QString displayName = entry.value(QStringLiteral("displayName")).toString().trimmed();
			if (displayName.isEmpty() || QRegularExpression(QStringLiteral("^\\d+$")).match(displayName).hasMatch())
				displayName = entry.value(QStringLiteral("login")).toString().trimmed();
			if (displayName.isEmpty() || QRegularExpression(QStringLiteral("^\\d+$")).match(displayName).hasMatch())
				displayName = QStringLiteral("Unknown Streamer");
			discordStreamer_->addItem(QStringLiteral("%1 (%2)")
				.arg(displayName,
					entry.value(QStringLiteral("silent")).toBool() ? QStringLiteral("Silent") : QStringLiteral("Notifications On")),
				entry.value(QStringLiteral("id")).toString());
		}
		const int index = discordStreamer_->findData(selected);
		if (index >= 0) discordStreamer_->setCurrentIndex(index);
		const QJsonObject destination = response.value(QStringLiteral("destination")).toObject();
		QString guildName = destination.value(QStringLiteral("guildName")).toString().trimmed();
		QString channelName = destination.value(QStringLiteral("channelName")).toString().trimmed();
		if (guildName.isEmpty()) guildName = QStringLiteral("Server Name Unavailable");
		if (channelName.isEmpty()) channelName = QStringLiteral("Channel Name Unavailable");
		discordStatus_->setText(settings.value(QStringLiteral("channelId")).toString().isEmpty()
			? QStringLiteral("Choose a Discord server and channel in the dashboard first.")
			: QStringLiteral("Destination: %1 / #%2").arg(guildName, channelName));
		discordOptionsPanel_->setEnabled(true);
	});
}
