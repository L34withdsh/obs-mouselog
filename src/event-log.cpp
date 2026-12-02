#include "event-log.hpp"

#include "util.hpp"

#include <obs-module.h>

#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <filesystem>
#include <string>

namespace ml {

namespace {

constexpr uint64_t kHistorySpanNs = 120ULL * 1000000000ULL;
constexpr size_t kMaxHistoryEvents = 1000000;
constexpr uint64_t kReplayCsvWindowNs = 90ULL * 1000000000ULL;

void WriteEventTo(FILE *file, const RawEvent &ev)
{
	const char kind = (char)ev.kind;
	fprintf(file, "%" PRIu64 ",%c,%u,%d,%d,%d,%u\n", ev.t_ns, kind, (unsigned)ev.code, (int)ev.value,
		(int)ev.dx, (int)ev.dy, (unsigned)ev.flags);
}

std::string JsonEscape(const std::string &in)
{
	std::string out;
	out.reserve(in.size() + 8);
	for (unsigned char c : in) {
		switch (c) {
		case '\\':
			out += "\\\\";
			break;
		case '"':
			out += "\\\"";
			break;
		case '\n':
			out += "\\n";
			break;
		case '\r':
			out += "\\r";
			break;
		case '\t':
			out += "\\t";
			break;
		default:
			if (c < 0x20) {
				char buf[8];
				snprintf(buf, sizeof(buf), "\\u%04x", c);
				out += buf;
			} else {
				out += (char)c;
			}
			break;
		}
	}
	return out;
}

} // namespace

EventLogger::~EventLogger()
{
	Stop();
}

bool EventLogger::Start(const Settings &settings, uint32_t fps_num, uint32_t fps_den)
{
	if (Active()) {
		return true;
	}

	settings_ = settings;
	fps_num_ = fps_num ? fps_num : 60;
	fps_den_ = fps_den ? fps_den : 1;

	const char *version = obs_get_version_string();
	obs_version_ = version ? version : "";

	start_qpc_ = os_gettime_ns();
	start_unix_ = UnixTimeNs();

	std::string root = settings_.log_dir;
	if (root.empty()) {
		root = DefaultLogDir();
	}
	if (root.empty() || !EnsureDir(root)) {
		blog(LOG_WARNING, "[obs-mouselog] cannot create log directory '%s'", root.c_str());
		return false;
	}

	const std::string stamp = LocalStampForPath();
	std::string dir = JoinPath(root, stamp);
	for (int i = 2; PathExists(dir) && i < 1000; ++i) {
		dir = JoinPath(root, stamp + "_" + std::to_string(i));
	}
	if (!EnsureDir(dir)) {
		blog(LOG_WARNING, "[obs-mouselog] cannot create session directory '%s'", dir.c_str());
		return false;
	}

	{
		std::lock_guard<std::mutex> lock(meta_mutex_);
		session_dir_ = dir;
		events_path_.clear();
	}

	if (settings_.save_session_log) {
		const std::string path = JoinPath(dir, "events.csv");
		file_ = _wfopen(Utf8ToWide(path).c_str(), L"wb");
		if (file_) {
			setvbuf(file_, nullptr, _IOFBF, 1 << 20);
			std::lock_guard<std::mutex> lock(meta_mutex_);
			events_path_ = path;
		} else {
			blog(LOG_WARNING, "[obs-mouselog] cannot open '%s' for writing", path.c_str());
		}
	}

	total_.store(0);
	dropped_.store(0);
	rate_.store(0);
	marker_index_.store(0);
	{
		std::lock_guard<std::mutex> lock(history_mutex_);
		history_.clear();
	}

	if (file_) {
		WriteHeader();
	}
	WriteSessionJson(false);

	started_ = true;
	active_.store(true, std::memory_order_release);
	running_.store(true, std::memory_order_release);
	writer_ = std::thread(&EventLogger::WriterLoop, this);

	blog(LOG_INFO, "[obs-mouselog] recording session '%s'", dir.c_str());
	return true;
}

void EventLogger::Stop()
{
	if (!started_) {
		return;
	}
	started_ = false;

	active_.store(false, std::memory_order_release);
	running_.store(false, std::memory_order_release);

	if (writer_.joinable()) {
		writer_.join();
	}

	if (file_) {
		fflush(file_);
		fclose(file_);
		file_ = nullptr;
	}

	WriteSessionJson(true);
	CleanupSessionDir();
	rate_.store(0);
}

void EventLogger::CleanupSessionDir()
{
	std::string dir;
	{
		std::lock_guard<std::mutex> lock(meta_mutex_);
		dir = session_dir_;
	}
	if (dir.empty() || settings_.save_session_log) {
		return;
	}

	const std::filesystem::path path(Utf8ToWide(dir));
	std::error_code ec;
	bool keep = false;

	for (std::filesystem::directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec)) {
		const std::string name = it->path().filename().u8string();
		if (name.find(".mouselog.") != std::string::npos) {
			keep = true;
			break;
		}
	}

	if (!keep) {
		std::filesystem::remove_all(path, ec);
		if (ec) {
			blog(LOG_WARNING, "[obs-mouselog] cannot remove session directory '%s'", dir.c_str());
		} else {
			blog(LOG_INFO, "[obs-mouselog] removed session directory '%s'", dir.c_str());
		}
		std::lock_guard<std::mutex> lock(meta_mutex_);
		session_dir_.clear();
		events_path_.clear();
	}
}

void EventLogger::WriteHeader()
{
	std::lock_guard<std::mutex> lock(meta_mutex_);

	fprintf(file_, "# obs-mouselog v1\n");
	fprintf(file_, "# session=%s\n", session_dir_.c_str());
	fprintf(file_, "# start_unix_ns=%" PRIu64 "\n", start_unix_);
	fprintf(file_, "# start_qpc_ns=%" PRIu64 "\n", start_qpc_);
	fprintf(file_, "# obs_version=%s\n", obs_version_.c_str());
	fprintf(file_, "# fps=%u/%u\n", fps_num_, fps_den_);
	fprintf(file_, "t_ns,kind,code,value,dx,dy,flags\n");
	fflush(file_);
}

void EventLogger::WriteSessionJson(bool finishing)
{
	std::string dir;
	std::string events;
	{
		std::lock_guard<std::mutex> lock(meta_mutex_);
		dir = session_dir_;
		events = events_path_;
	}
	if (dir.empty()) {
		return;
	}

	obs_data_t *data = obs_data_create();
	obs_data_set_int(data, "version", 1);
	obs_data_set_string(data, "session_dir", dir.c_str());
	if (!events.empty()) {
		obs_data_set_string(data, "events_file", events.c_str());
	}
	obs_data_set_int(data, "start_unix_ns", (long long)start_unix_);
	obs_data_set_int(data, "start_qpc_ns", (long long)start_qpc_);
	obs_data_set_string(data, "obs_version", obs_version_.c_str());
	obs_data_set_int(data, "fps_num", (long long)fps_num_);
	obs_data_set_int(data, "fps_den", (long long)fps_den_);
	obs_data_set_string(data, "log_dir", settings_.log_dir.c_str());
	obs_data_set_string(data, "game_exe", settings_.game_exe.c_str());
	obs_data_set_bool(data, "only_foreground", settings_.only_foreground);
	obs_data_set_bool(data, "include_keyboard", settings_.include_keyboard);

	if (finishing) {
		obs_data_set_int(data, "ended_unix_ns", (long long)UnixTimeNs());
		obs_data_set_int(data, "total_events", (long long)total_.load());
		obs_data_set_int(data, "dropped_events", (long long)dropped_.load());
	}

	const std::string path = JoinPath(dir, "session.json");
	obs_data_save_json_safe(data, path.c_str(), "tmp", "bak");
	obs_data_release(data);
}

void EventLogger::Push(const RawEvent &ev)
{
	if (!active_.load(std::memory_order_acquire)) {
		return;
	}

	if (!ring_.Push(ev)) {
		dropped_.fetch_add(1, std::memory_order_relaxed);
		return;
	}

	total_.fetch_add(1, std::memory_order_relaxed);

	{
		std::lock_guard<std::mutex> lock(history_mutex_);
		history_.push_back(ev);
		const uint64_t cutoff = ev.t_ns > kHistorySpanNs ? ev.t_ns - kHistorySpanNs : 0;
		while (!history_.empty() &&
		       (history_.front().t_ns < cutoff || history_.size() > kMaxHistoryEvents)) {
			history_.pop_front();
		}
	}
}

void EventLogger::PushFocus(bool foreground)
{
	RawEvent ev;
	ev.t_ns = os_gettime_ns();
	ev.kind = EventKind_Focus;
	ev.value = foreground ? 1 : 0;
	Push(ev);
}

void EventLogger::PushMarker()
{
	RawEvent ev;
	ev.t_ns = os_gettime_ns();
	ev.kind = EventKind_Marker;
	ev.code = (uint16_t)(marker_index_.fetch_add(1) & 0xFFFF);
	Push(ev);
}

void EventLogger::WriteEvent(const RawEvent &ev)
{
	if (!file_) {
		return;
	}
	WriteEventTo(file_, ev);
}

std::string EventLogger::WriteReplayCsv(const std::string &replay_path, uint64_t end_qpc_ns)
{
	std::vector<RawEvent> events;
	uint64_t start_ns = 0;

	{
		std::lock_guard<std::mutex> lock(history_mutex_);
		start_ns = end_qpc_ns > kReplayCsvWindowNs ? end_qpc_ns - kReplayCsvWindowNs : 0;

		for (const RawEvent &ev : history_) {
			if (ev.t_ns >= start_ns && ev.t_ns <= end_qpc_ns) {
				events.push_back(ev);
			}
		}
	}

	std::string path = replay_path + ".mouselog.csv";
	FILE *file = _wfopen(Utf8ToWide(path).c_str(), L"wb");
	if (!file) {
		const std::string fallback = JoinPath(SessionDir(), FileNameOf(replay_path) + ".mouselog.csv");
		file = _wfopen(Utf8ToWide(fallback).c_str(), L"wb");
		if (file) {
			path = fallback;
			blog(LOG_WARNING, "[obs-mouselog] video folder not writable, wrote '%s'", path.c_str());
		}
	}
	if (!file) {
		blog(LOG_WARNING, "[obs-mouselog] cannot open '%s' for writing", path.c_str());
		return std::string();
	}

	const std::string session = SessionDir();
	fprintf(file, "# obs-mouselog v1 (replay window)\n");
	fprintf(file, "# session=%s\n", session.c_str());
	fprintf(file, "# window_start_qpc_ns=%" PRIu64 "\n", start_ns);
	fprintf(file, "# window_end_qpc_ns=%" PRIu64 "\n", end_qpc_ns);
	fprintf(file, "# fps=%u/%u\n", fps_num_, fps_den_);
	fprintf(file, "t_ns,kind,code,value,dx,dy,flags\n");
	for (const RawEvent &ev : events) {
		WriteEventTo(file, ev);
	}
	fflush(file);
	fclose(file);

	blog(LOG_INFO, "[obs-mouselog] wrote '%s' (%zu events)", path.c_str(), events.size());
	return path;
}

void EventLogger::WriterLoop()
{
	using clock = std::chrono::steady_clock;

	RawEvent batch[2048];
	auto window_start = clock::now();
	auto last_flush = window_start;
	uint32_t window_count = 0;

	while (running_.load(std::memory_order_acquire)) {
		const size_t count = ring_.Pop(batch, 2048);
		if (!count) {
			std::this_thread::sleep_for(std::chrono::milliseconds(8));
			continue;
		}

		for (size_t i = 0; i < count; ++i) {
			WriteEvent(batch[i]);
		}
		window_count += (uint32_t)count;

		const auto now = clock::now();
		if (now - window_start >= std::chrono::seconds(1)) {
			rate_.store(window_count, std::memory_order_relaxed);
			window_count = 0;
			window_start = now;
		}
		if (file_ && now - last_flush >= std::chrono::milliseconds(500)) {
			fflush(file_);
			last_flush = now;
		}
	}

	for (;;) {
		const size_t count = ring_.Pop(batch, 2048);
		if (!count) {
			break;
		}
		for (size_t i = 0; i < count; ++i) {
			WriteEvent(batch[i]);
		}
	}
}

void EventLogger::OnReplaySaved(const std::string &replay_path, const std::string &sidecar_path)
{
	std::string dir;
	{
		std::lock_guard<std::mutex> lock(meta_mutex_);
		dir = session_dir_;
	}
	if (dir.empty()) {
		return;
	}

	std::lock_guard<std::mutex> lock(save_mutex_);
	const std::string path = JoinPath(dir, "saves.jsonl");
	FILE *file = _wfopen(Utf8ToWide(path).c_str(), L"ab");
	if (!file) {
		return;
	}

	fprintf(file, "{\"t_ns\":%" PRIu64 ",\"replay\":\"%s\",\"sidecar\":\"%s\"}\n", UnixTimeNs(),
		JsonEscape(replay_path).c_str(), JsonEscape(sidecar_path).c_str());
	fclose(file);
}

std::string EventLogger::SessionDir() const
{
	std::lock_guard<std::mutex> lock(meta_mutex_);
	return session_dir_;
}

std::string EventLogger::EventsPath() const
{
	std::lock_guard<std::mutex> lock(meta_mutex_);
	return events_path_;
}

} // namespace ml
