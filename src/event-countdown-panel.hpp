#pragma once

#include <QJsonObject>
#include <QWidget>

#include <functional>

class QCheckBox;
class QComboBox;
class QDateTimeEdit;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;

class EventCountdownPanel final : public QWidget {
public:
	using Request = std::function<void(const QJsonObject &)>;
	EventCountdownPanel(Request request, std::function<void()> installSource, QWidget *parent = nullptr);
	void setConnection(bool connected, bool sourceAvailable = false);
	void finish(const QJsonObject &response, const QString &error);
	void loadIfNeeded();

private:
	enum class Action { Load, SaveEvent, DeleteEvent, SaveSettings };
	void begin(Action action, const QJsonObject &payload = {});
	void populateEvents(const QString &selectedId);
	void populateEvent();
	void populateSettings();
	void updateControls();
	void saveEvent(bool remove);
	void saveSettings();

	Request request_;
	QJsonObject snapshot_;
	QString selectedAfterSave_;
	Action action_ = Action::Load;
	bool connected_ = false;
	bool busy_ = false;
	QLabel *status_;
	QPushButton *reload_;
	QPushButton *install_;
	QWidget *eventEditor_;
	QWidget *settingsEditor_;
	QComboBox *event_;
	QLineEdit *title_;
	QDateTimeEdit *date_;
	QCheckBox *enabled_;
	QPushButton *remove_;
	QComboBox *mode_;
	QComboBox *transition_;
	QComboBox *alignment_;
	QSpinBox *interval_;
	QSpinBox *transitionMs_;
	QSpinBox *fontSize_;
	QSpinBox *completionSeconds_;
	QPushButton *color_;
	QPushButton *background_;
	QCheckBox *transparent_;
	QCheckBox *showTitle_;
	QLineEdit *completionText_;
};
