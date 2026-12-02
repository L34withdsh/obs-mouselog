#pragma once

#include "event.hpp"
#include "ring.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ml {

class EventLogger {
public:
	EventLogger() = default;
	~EventLogger();

	bool Start(const Settings &settings, uint32_t fps_num, uint32_t fps_den);
	void Stop();

	bool Active() const { return active_.load(std::memory_order_acquire); }

	void Push(const RawEvent &ev);
	void PushFocus(bool foreground);
	void PushMarker();
	void OnReplaySaved(const std::string &replay_path, const std::string &sidecar_path);

	/* Writes a per-replay CSV with the last 90 seconds of events.  Returns the
	 * path, or an empty string on failure. */
	std::string WriteReplayCsv(const std::string &replay_path, uint64_t end_qpc_ns);

	uint64_t Total() const { return total_.load(std::memory_order_relaxed); }
	uint64_t Dropped() const { return dropped_.load(std::memory_order_relaxed); }
	uint32_t Rate() const { return rate_.load(std::memory_order_relaxed); }

	std::string SessionDir() const;
	std::string EventsPath() const;
	uint64_t StartUnix() const { return start_unix_; }
	uint32_t FpsNum() const { return fps_num_; }
	uint32_t FpsDen() const { return fps_den_; }
	bool OnlyForeground() const { return settings_.only_foreground; }

private:
	void WriterLoop();
	void WriteEvent(const RawEvent &ev);
	void WriteSessionJson(bool finishing);
	void WriteHeader();
	void CleanupSessionDir();

	Settings settings_;
	mutable std::mutex meta_mutex_;
	std::string session_dir_;
	std::string events_path_;
	std::string obs_version_;
	uint64_t start_unix_ = 0;
	uint64_t start_qpc_ = 0;
	uint32_t fps_num_ = 60;
	uint32_t fps_den_ = 1;

	std::atomic<bool> active_{false};
	std::atomic<bool> running_{false};
	bool started_ = false;
	std::thread writer_;
	FILE *file_ = nullptr;

	SpscRing<RawEvent, 1u << 17> ring_;
	std::mutex history_mutex_;
	std::deque<RawEvent> history_;
	std::atomic<uint64_t> total_{0};
	std::atomic<uint64_t> dropped_{0};
	std::atomic<uint32_t> rate_{0};
	std::atomic<uint64_t> marker_index_{0};

	std::mutex save_mutex_;
};

} // namespace ml
