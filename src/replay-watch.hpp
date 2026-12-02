#pragma once

#include "event.hpp"

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

struct obs_output;
struct encoder_packet;
struct encoder_packet_time;
struct calldata;

namespace ml {

class EventLogger;

struct PacketSample {
	int64_t pts = 0;
	uint64_t cts_ns = 0;
};

class ReplayWatcher {
public:
	explicit ReplayWatcher(EventLogger *logger);
	~ReplayWatcher();

	void ConnectOutput();
	void OnSaved();
	void OnSavedFromFrontend();
	void Shutdown();

	const std::string &LastSidecar() const { return last_sidecar_; }

private:
	struct Snapshot {
		uint64_t qpc_ns = 0;
		uint64_t video_ns = 0;
		uint64_t wall_ns = 0;
		uint64_t last_cts_ns = 0;
		std::vector<PacketSample> packets;
	};

	static void OnSavingSignal(void *data, calldata *cd);
	static void OnSavedSignal(void *data, calldata *cd);
	static void OnPacket(obs_output *output, encoder_packet *pkt, encoder_packet_time *pkt_time, void *data);

	void CaptureAnchor();
	void ReleaseOutput();
	void WriteSidecar(const std::string &replay_path, const Snapshot &snap);

	EventLogger *logger_ = nullptr;
	obs_output *output_ = nullptr;

	std::mutex mutex_;
	std::deque<PacketSample> packets_;
	Snapshot pending_;
	bool anchor_valid_ = false;
	int max_time_sec_ = 0;
	std::string last_sidecar_;
};

} // namespace ml
