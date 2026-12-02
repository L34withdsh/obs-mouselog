#include "dock.hpp"

#include "event-log.hpp"
#include "replay-watch.hpp"
#include "util.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <QCheckBox>
#include <QDesktopServices>
#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace ml {

namespace {

QString Text(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

} // namespace

Dock::Dock(EventLogger *logger, ReplayWatcher *watcher, Settings *settings, const DockCallbacks &callbacks,
	   QWidget *parent)
	: QWidget(parent), logger_(logger), watcher_(watcher), settings_(settings), callbacks_(callbacks)
{
	setWindowTitle(Text("Dock.Title"));

	auto *layout = new QVBoxLayout(this);
	layout->setContentsMargins(8, 8, 8, 8);
	layout->setSpacing(6);

	status_ = new QLabel(this);
	QFont status_font = status_->font();
	status_font.setBold(true);
	status_->setFont(status_font);

	detail_ = new QLabel(this);
	detail_->setWordWrap(true);

	auto *buttons = new QHBoxLayout();
	start_ = new QPushButton(Text("Dock.Start"), this);
	stop_ = new QPushButton(Text("Dock.Stop"), this);
	buttons->addWidget(start_);
	buttons->addWidget(stop_);

	auto *buttons2 = new QHBoxLayout();
	save_ = new QPushButton(Text("Dock.SaveReplay"), this);
	folder_ = new QPushButton(Text("Dock.OpenFolder"), this);
	buttons2->addWidget(save_);
	buttons2->addWidget(folder_);

	foreground_ = new QCheckBox(Text("Dock.ForegroundOnly"), this);
	foreground_->setChecked(settings_->only_foreground);

	auto_start_ = new QCheckBox(Text("Dock.AutoStart"), this);
	auto_start_->setChecked(settings_->auto_start);

	follow_ = new QCheckBox(Text("Dock.FollowBuffer"), this);
	follow_->setChecked(settings_->follow_replay_buffer);

	auto *process_row = new QHBoxLayout();
	process_row->addWidget(new QLabel(Text("Dock.ProcessName"), this));
	process_ = new QLineEdit(QString::fromStdString(settings_->game_exe), this);
	process_row->addWidget(process_, 1);

	hint_ = new QLabel(Text("Dock.Hint"), this);
	hint_->setWordWrap(true);
	hint_->setStyleSheet("color: palette(mid);");

	layout->addWidget(status_);
	layout->addWidget(detail_);
	layout->addLayout(buttons);
	layout->addLayout(buttons2);
	layout->addWidget(foreground_);
	layout->addWidget(auto_start_);
	layout->addWidget(follow_);
	layout->addLayout(process_row);
	layout->addWidget(hint_);
	layout->addStretch(1);

	connect(start_, &QPushButton::clicked, this, [this]() {
		if (callbacks_.start) {
			callbacks_.start();
		}
		Refresh();
	});
	connect(stop_, &QPushButton::clicked, this, [this]() {
		if (callbacks_.stop) {
			callbacks_.stop();
		}
		Refresh();
	});
	connect(save_, &QPushButton::clicked, this, [this]() {
		if (callbacks_.save_replay) {
			callbacks_.save_replay();
		}
	});
	connect(folder_, &QPushButton::clicked, this, [this]() {
		std::string dir = settings_->log_dir.empty() ? DefaultLogDir() : settings_->log_dir;
		EnsureDir(dir);
		QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdString(dir)));
	});
	connect(foreground_, &QCheckBox::toggled, this, [this](bool checked) {
		settings_->only_foreground = checked;
		if (callbacks_.settings_changed) {
			callbacks_.settings_changed();
		}
	});
	connect(auto_start_, &QCheckBox::toggled, this, [this](bool checked) {
		settings_->auto_start = checked;
		if (callbacks_.settings_changed) {
			callbacks_.settings_changed();
		}
	});
	connect(follow_, &QCheckBox::toggled, this, [this](bool checked) {
		settings_->follow_replay_buffer = checked;
		if (callbacks_.settings_changed) {
			callbacks_.settings_changed();
		}
	});
	connect(process_, &QLineEdit::editingFinished, this, [this]() {
		settings_->game_exe = process_->text().toStdString();
		if (callbacks_.settings_changed) {
			callbacks_.settings_changed();
		}
	});

	timer_ = new QTimer(this);
	connect(timer_, &QTimer::timeout, this, [this]() { Refresh(); });
	timer_->start(500);

	Refresh();
}

Dock::~Dock() = default;

void Dock::Refresh()
{
	const bool active = logger_ && logger_->Active();
	status_->setText(active ? Text("Dock.Recording") : Text("Dock.Idle"));

	if (active) {
		const uint64_t now = UnixTimeNs();
		const uint64_t start = logger_->StartUnix();
		const double seconds = (now > start) ? (double)(now - start) / 1e9 : 0.0;
		const int total_seconds = (int)seconds;
		const QString elapsed = QString::asprintf("%02d:%02d", total_seconds / 60, total_seconds % 60);

		detail_->setText(Text("Dock.Stats")
					 .arg(elapsed)
					 .arg((qulonglong)logger_->Total())
					 .arg((qulonglong)logger_->Rate())
					 .arg((qulonglong)logger_->Dropped()));
	} else {
		const std::string dir = logger_ ? logger_->SessionDir() : std::string();
		detail_->setText(dir.empty() ? Text("Dock.NoSession")
					     : Text("Dock.LastSession").arg(QString::fromStdString(dir)));
	}

	start_->setEnabled(!active);
	stop_->setEnabled(active);
	save_->setEnabled(obs_frontend_replay_buffer_active());

	if (watcher_ && !watcher_->LastSidecar().empty()) {
		hint_->setText(Text("Dock.LastSidecar").arg(QString::fromStdString(watcher_->LastSidecar())));
	}
}

} // namespace ml
