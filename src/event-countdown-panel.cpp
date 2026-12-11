#include "event-countdown-panel.hpp"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDateTimeEdit>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QUuid>
#include <QVBoxLayout>

#include <utility>

namespace {
QSpinBox *addNumber(QFormLayout *form, const QString &label, int min, int max)
{
	auto *field = new QSpinBox();
	field->setRange(min, max);
	form->addRow(label, field);
	return field;
}

QPushButton *addColor(QFormLayout *form, const QString &label)
{
	auto *button = new QPushButton();
	form->addRow(label, button);
	QObject::connect(button, &QPushButton::clicked, button, [button, label] {
		const QColor color = QColorDialog::getColor(QColor(button->text()), button, label);
		if (color.isValid()) button->setText(color.name());
	});
	return button;
}

QLineEdit *addText(QFormLayout *form, const QString &label)
{
	auto *field = new QLineEdit();
	field->setMaxLength(100);
	form->addRow(label, field);
	return field;
}
}

EventCountdownPanel::EventCountdownPanel(Request request, std::function<void()> installSource, QWidget *parent)
	: QWidget(parent), request_(std::move(request))
{
	auto *layout = new QVBoxLayout(this);
	status_ = new QLabel();
	status_->setWordWrap(true);
	status_->setTextFormat(Qt::PlainText);
	layout->addWidget(status_);
	auto *actions = new QHBoxLayout();
	reload_ = new QPushButton(QStringLiteral("Reload Saved Settings"));
	install_ = new QPushButton(QStringLiteral("Install / Update Browser Source"));
	actions->addWidget(reload_);
	actions->addWidget(install_);
	layout->addLayout(actions);

	auto *eventGroup = new QGroupBox(QStringLiteral("Scheduled Events"));
	eventEditor_ = eventGroup;
	auto *events = new QFormLayout(eventGroup);
	event_ = new QComboBox();
	event_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	event_->setMinimumContentsLength(12);
	events->addRow(QStringLiteral("Select Event"), event_);
	title_ = addText(events, QStringLiteral("Event Name"));
	date_ = new QDateTimeEdit();
	date_->setTimeSpec(Qt::UTC);
	date_->setCalendarPopup(true);
	date_->setDisplayFormat(QStringLiteral("yyyy-MM-dd HH:mm 'UTC'"));
	date_->setDateRange(QDate(1, 1, 1), QDate(9999, 12, 31));
	events->addRow(QStringLiteral("Date and Time"), date_);
	enabled_ = new QCheckBox(QStringLiteral("Show on Overlay"));
	events->addRow(enabled_);
	auto *eventActions = new QHBoxLayout();
	auto *save = new QPushButton(QStringLiteral("Save Event"));
	remove_ = new QPushButton(QStringLiteral("Delete Event"));
	eventActions->addWidget(save);
	eventActions->addWidget(remove_);
	events->addRow(eventActions);
	layout->addWidget(eventEditor_);

	auto *settingsGroup = new QGroupBox(QStringLiteral("Overlay Settings"));
	settingsEditor_ = settingsGroup;
	auto *form = new QFormLayout(settingsGroup);
	mode_ = new QComboBox();
	mode_->addItem(QStringLiteral("Next Event"), QStringLiteral("next"));
	mode_->addItem(QStringLiteral("Rotate Events"), QStringLiteral("cycle"));
	form->addRow(QStringLiteral("Display Mode"), mode_);
	interval_ = addNumber(form, QStringLiteral("Seconds per Event"), 3, 300);
	transition_ = new QComboBox();
	transition_->addItem(QStringLiteral("None"), QStringLiteral("none"));
	transition_->addItem(QStringLiteral("Fade"), QStringLiteral("fade"));
	transition_->addItem(QStringLiteral("Slide Up"), QStringLiteral("slide"));
	form->addRow(QStringLiteral("Transition"), transition_);
	transitionMs_ = addNumber(form, QStringLiteral("Transition Length (ms)"), 100, 1500);
	color_ = addColor(form, QStringLiteral("Text Color"));
	background_ = addColor(form, QStringLiteral("Background Color"));
	transparent_ = new QCheckBox(QStringLiteral("Transparent Background"));
	form->addRow(transparent_);
	fontSize_ = addNumber(form, QStringLiteral("Font Size (px)"), 16, 180);
	alignment_ = new QComboBox();
	alignment_->addItem(QStringLiteral("Left"), QStringLiteral("left"));
	alignment_->addItem(QStringLiteral("Center"), QStringLiteral("center"));
	alignment_->addItem(QStringLiteral("Right"), QStringLiteral("right"));
	form->addRow(QStringLiteral("Text Alignment"), alignment_);
	showTitle_ = new QCheckBox(QStringLiteral("Show Event Name"));
	form->addRow(showTitle_);
	completionSeconds_ = addNumber(form, QStringLiteral("Completion Hold (seconds)"), 0, 120);
	completionText_ = addText(form, QStringLiteral("Completion Text"));
	auto *saveOverlay = new QPushButton(QStringLiteral("Save Overlay Settings"));
	form->addRow(saveOverlay);
	layout->addWidget(settingsEditor_);
	layout->addStretch();

	connect(reload_, &QPushButton::clicked, this, [this] { begin(Action::Load); });
	connect(install_, &QPushButton::clicked, this, std::move(installSource));
	connect(event_, &QComboBox::currentIndexChanged, this, [this] { populateEvent(); });
	connect(save, &QPushButton::clicked, this, [this] { saveEvent(false); });
	connect(remove_, &QPushButton::clicked, this, [this] {
		if (QMessageBox::question(this, QStringLiteral("Delete Event"),
			QStringLiteral("Delete this event from the schedule?")) == QMessageBox::Yes) saveEvent(true);
	});
	connect(saveOverlay, &QPushButton::clicked, this, [this] { saveSettings(); });
	setConnection(false);
}

void EventCountdownPanel::setConnection(bool connected, bool sourceAvailable)
{
	const bool previouslyConnected = connected_;
	connected_ = connected;
	install_->setEnabled(connected && sourceAvailable);
	if (!connected_) {
		busy_ = false;
		snapshot_ = {};
		selectedAfterSave_.clear();
		populateEvents({});
		populateSettings();
		status_->setText(QStringLiteral("Pair OBS to manage your Event Countdown."));
	} else if (!previouslyConnected) {
		status_->setText(QStringLiteral("Reload Saved Settings to load your schedule."));
	}
	updateControls();
}

void EventCountdownPanel::loadIfNeeded()
{
	if (snapshot_.isEmpty()) begin(Action::Load);
}

void EventCountdownPanel::begin(Action action, const QJsonObject &payload)
{
	if (!connected_ || busy_) return;
	action_ = action;
	busy_ = true;
	status_->setText(action == Action::Load ? QStringLiteral("Loading…") : QStringLiteral("Saving…"));
	updateControls();
	request_(payload);
}

void EventCountdownPanel::finish(const QJsonObject &response, const QString &error)
{
	busy_ = false;
	if (!error.isEmpty()) {
		status_->setText(error);
		updateControls();
		return;
	}
	const QString selectedId = action_ == Action::Load ? event_->currentData().toString() : selectedAfterSave_;
	snapshot_ = response;
	if (action_ != Action::SaveSettings) populateEvents(selectedId);
	if (action_ == Action::Load || action_ == Action::SaveSettings) populateSettings();
	switch (action_) {
	case Action::Load:
		status_->setText(snapshot_.value(QStringLiteral("events")).toArray().isEmpty()
			? QStringLiteral("No scheduled events. Add an event to show it on the overlay.") : QString());
		break;
	case Action::SaveEvent: status_->setText(QStringLiteral("Event saved.")); break;
	case Action::DeleteEvent: status_->setText(QStringLiteral("Event deleted.")); break;
	case Action::SaveSettings: status_->setText(QStringLiteral("Overlay settings saved.")); break;
	}
	updateControls();
}

void EventCountdownPanel::populateEvents(const QString &selectedId)
{
	const QSignalBlocker blocker(event_);
	event_->clear();
	event_->addItem(QStringLiteral("New Event"), QString());
	for (const auto &value : snapshot_.value(QStringLiteral("events")).toArray()) {
		const auto item = value.toObject();
		const auto date = QDateTime::fromString(item.value(QStringLiteral("startsAt")).toString(), Qt::ISODateWithMs);
		event_->addItem(QStringLiteral("%1 · %2%3").arg(item.value(QStringLiteral("title")).toString(),
			date.toString(QStringLiteral("yyyy-MM-dd HH:mm 'UTC'")),
			item.value(QStringLiteral("enabled")).toBool() ? QString() : QStringLiteral(" (Hidden)")),
			item.value(QStringLiteral("id")).toString());
	}
	event_->setCurrentIndex(qMax(0, event_->findData(selectedId)));
	populateEvent();
}

void EventCountdownPanel::populateEvent()
{
	const QString id = event_->currentData().toString();
	for (const auto &value : snapshot_.value(QStringLiteral("events")).toArray()) {
		const auto item = value.toObject();
		if (item.value(QStringLiteral("id")).toString() != id) continue;
		title_->setText(item.value(QStringLiteral("title")).toString());
		date_->setDateTime(QDateTime::fromString(item.value(QStringLiteral("startsAt")).toString(), Qt::ISODateWithMs));
		enabled_->setChecked(item.value(QStringLiteral("enabled")).toBool());
		remove_->setEnabled(true);
		return;
	}
	title_->clear();
	const auto nextHour = QDateTime::currentDateTimeUtc().addSecs(3600);
	date_->setDateTime(QDateTime(nextHour.date(), QTime(nextHour.time().hour(), 0), Qt::UTC));
	enabled_->setChecked(true);
	remove_->setEnabled(false);
}

void EventCountdownPanel::populateSettings()
{
	const auto settings = snapshot_.value(QStringLiteral("settings")).toObject();
	mode_->setCurrentIndex(mode_->findData(settings.value(QStringLiteral("mode")).toString()));
	interval_->setValue(settings.value(QStringLiteral("intervalSeconds")).toInt());
	transition_->setCurrentIndex(transition_->findData(settings.value(QStringLiteral("transition")).toString()));
	transitionMs_->setValue(settings.value(QStringLiteral("transitionMs")).toInt());
	color_->setText(settings.value(QStringLiteral("color")).toString());
	background_->setText(settings.value(QStringLiteral("background")).toString());
	transparent_->setChecked(settings.value(QStringLiteral("transparent")).toBool());
	fontSize_->setValue(settings.value(QStringLiteral("fontSize")).toInt());
	alignment_->setCurrentIndex(alignment_->findData(settings.value(QStringLiteral("alignment")).toString()));
	showTitle_->setChecked(settings.value(QStringLiteral("showTitle")).toBool());
	completionSeconds_->setValue(settings.value(QStringLiteral("completionSeconds")).toInt());
	completionText_->setText(settings.value(QStringLiteral("completionText")).toString());
}

void EventCountdownPanel::updateControls()
{
	reload_->setEnabled(connected_ && !busy_);
	const bool editable = connected_ && !busy_ && !snapshot_.isEmpty();
	eventEditor_->setEnabled(editable);
	settingsEditor_->setEnabled(editable);
}

void EventCountdownPanel::saveEvent(bool remove)
{
	const QString id = event_->currentData().toString();
	QJsonArray events;
	for (const auto &value : snapshot_.value(QStringLiteral("events")).toArray()) {
		if (value.toObject().value(QStringLiteral("id")).toString() != id) events.append(value);
	}
	selectedAfterSave_.clear();
	if (!remove) {
		if (title_->text().trimmed().isEmpty()) {
			status_->setText(QStringLiteral("Enter an event name."));
			return;
		}
		selectedAfterSave_ = id.isEmpty() ? QUuid::createUuid().toString(QUuid::WithoutBraces) : id;
		events.append(QJsonObject{{QStringLiteral("id"), selectedAfterSave_},
			{QStringLiteral("title"), title_->text()},
			{QStringLiteral("startsAt"), date_->dateTime().toUTC().toString(Qt::ISODateWithMs)},
			{QStringLiteral("enabled"), enabled_->isChecked()}});
	}
	begin(remove ? Action::DeleteEvent : Action::SaveEvent, {{QStringLiteral("revision"), snapshot_.value(QStringLiteral("revision"))},
		{QStringLiteral("events"), events}, {QStringLiteral("settings"), snapshot_.value(QStringLiteral("settings"))}});
}

void EventCountdownPanel::saveSettings()
{
	const QJsonObject settings{
		{QStringLiteral("mode"), mode_->currentData().toString()}, {QStringLiteral("intervalSeconds"), interval_->value()},
		{QStringLiteral("transition"), transition_->currentData().toString()}, {QStringLiteral("transitionMs"), transitionMs_->value()},
		{QStringLiteral("color"), color_->text()}, {QStringLiteral("background"), background_->text()},
		{QStringLiteral("transparent"), transparent_->isChecked()}, {QStringLiteral("fontSize"), fontSize_->value()},
		{QStringLiteral("alignment"), alignment_->currentData().toString()}, {QStringLiteral("showTitle"), showTitle_->isChecked()},
		{QStringLiteral("completionSeconds"), completionSeconds_->value()}, {QStringLiteral("completionText"), completionText_->text()}
	};
	begin(Action::SaveSettings, {{QStringLiteral("revision"), snapshot_.value(QStringLiteral("revision"))},
		{QStringLiteral("events"), snapshot_.value(QStringLiteral("events"))}, {QStringLiteral("settings"), settings}});
}
