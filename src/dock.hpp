#pragma once

#include "event.hpp"

#include <QWidget>

#include <functional>
#include <string>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTimer;

namespace ml {

class EventLogger;
class ReplayWatcher;

struct DockCallbacks {
	std::function<void()> start;
	std::function<void()> stop;
	std::function<void()> save_replay;
	std::function<void()> settings_changed;
};

class Dock : public QWidget {
public:
	Dock(EventLogger *logger, ReplayWatcher *watcher, Settings *settings, const DockCallbacks &callbacks,
	     QWidget *parent = nullptr);
	~Dock() override;

	void Refresh();

private:
	EventLogger *logger_ = nullptr;
	ReplayWatcher *watcher_ = nullptr;
	Settings *settings_ = nullptr;
	DockCallbacks callbacks_;

	QLabel *status_ = nullptr;
	QLabel *detail_ = nullptr;
	QLabel *hint_ = nullptr;
	QPushButton *start_ = nullptr;
	QPushButton *stop_ = nullptr;
	QPushButton *save_ = nullptr;
	QPushButton *folder_ = nullptr;
	QCheckBox *foreground_ = nullptr;
	QCheckBox *auto_start_ = nullptr;
	QCheckBox *follow_ = nullptr;
	QLineEdit *process_ = nullptr;
	QTimer *timer_ = nullptr;
};

} // namespace ml
