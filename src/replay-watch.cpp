#include "replay-watch.hpp"

#include "event-log.hpp"
#include "util.hpp"

#include <obs-frontend-api.h>
#include <obs.h>

namespace ml {

namespace {
constexpr size_t kMaxPacketSamples = 16384;

/* Query the replay buffer output directly instead of relying on the frontend's
 * lastReplay member, whose update order relative to the "saved" signal is not
 * guaranteed for plugins. */
std::string QueryLastReplayPath()
{
	obs_output_t *output = obs_frontend_get_replay_buffer_output();
	if (output) {
		proc_handler_t *handler = obs_output_get_proc_handler(output);
		if (handler) {
			calldata_t data = {0};
			proc_handler_call(handler, "get_last_replay", &data);
			const char *path = calldata_string(&data, "path");
			std::string result = path ? path : "";
			calldata_free(&data);
			obs_output_release(output);
			return result;
		}
		obs_output_release(output);
	}

	char *last = obs_frontend_get_last_replay();
	std::string result = last ? last : "";
	bfree(last);
	return result;
}
} // namespace

ReplayWatcher::ReplayWatcher(EventLogger *logger) : logger_(logger) {}

ReplayWatcher::~ReplayWatcher()
{
	Shutdown();
}

void ReplayWatcher::ConnectOutput()
{
	obs_output_t *output = obs_frontend_get_replay_buffer_output();
	if (!output) {
		return;
	}

	if (output == output_) {
		obs_output_release(output);
		return;
	}

	ReleaseOutput();
	output_ = output;

	/* A restarted replay buffer is a brand new output: packets left over from the
	 * previous one would otherwise be written into the sidecar as if they belonged
	 * to the same recording, which silently corrupts the frame timeline. */
	{
		std::lock_guard<std::mutex> lock(mutex_);
		packets_.clear();
		pending_ = Snapshot{};
		anchor_valid_ = false;
	}

	signal_handler_t *handler = obs_output_get_signal_handler(output_);
	if (handler) {
		signal_handler_connect(handler, "saving", &ReplayWatcher::OnSavingSignal, this);
		signal_handler_connect(handler, "saved", &ReplayWatcher::OnSavedSignal, this);
	}
	obs_output_add_packet_callback(output_, &ReplayWatcher::OnPacket, this);

	obs_data_t *settings = obs_output_get_settings(output_);
	if (settings) {
		max_time_sec_ = (int)obs_data_get_int(settings, "max_time_sec");
		obs_data_release(settings);
	}

	blog(LOG_INFO, "[obs-mouselog] replay buffer hooked (buffer length %d s)", max_time_sec_);
}

void ReplayWatcher::ReleaseOutput()
{
	if (!output_) {
		return;
	}

	signal_handler_t *handler = obs_output_get_signal_handler(output_);
	if (handler) {
		signal_handler_disconnect(handler, "saving", &ReplayWatcher::OnSavingSignal, this);
		signal_handler_disconnect(handler, "saved", &ReplayWatcher::OnSavedSignal, this);
	}
	obs_output_remove_packet_callback(output_, &ReplayWatcher::OnPacket, this);
	obs_output_release(output_);
	output_ = nullptr;
}

void ReplayWatcher::OnSavingSignal(void *data, calldata *cd)
{
	UNUSED_PARAMETER(cd);
	static_cast<ReplayWatcher *>(data)->CaptureAnchor();
}

void ReplayWatcher::OnSavedSignal(void *data, calldata *cd)
{
	UNUSED_PARAMETER(cd);
	/* The mux thread signals "saved"; the sidecar (and the frontend lookup)
	 * belong on the UI thread. */
	obs_queue_task(OBS_TASK_UI, [](void *param) { static_cast<ReplayWatcher *>(param)->OnSaved(); }, data,
		       false);
}

void ReplayWatcher::OnSavedFromFrontend()
{
	/* Fallback when the replay buffer output could not be hooked: the
	 * frontend event is the only "saved" notification we get. */
	if (!output_) {
		OnSaved();
	}
}

void ReplayWatcher::OnPacket(obs_output_t *output, encoder_packet *pkt, encoder_packet_time *pkt_time, void *data)
{
	UNUSED_PARAMETER(output);
	if (!data || !pkt || pkt->type != OBS_ENCODER_VIDEO) {
		return;
	}

	PacketSample sample;
	sample.pts = pkt->pts;
	sample.cts_ns = (pkt_time && pkt_time->cts) ? pkt_time->cts : 0;

	auto *self = static_cast<ReplayWatcher *>(data);
	std::lock_guard<std::mutex> lock(self->mutex_);
	self->packets_.push_back(sample);
	while (self->packets_.size() > kMaxPacketSamples) {
		self->packets_.pop_front();
	}
}

void ReplayWatcher::CaptureAnchor()
{
	std::lock_guard<std::mutex> lock(mutex_);

	pending_.qpc_ns = os_gettime_ns();
	pending_.video_ns = obs_get_video_frame_time();
	pending_.wall_ns = UnixTimeNs();
	pending_.last_cts_ns = packets_.empty() ? 0 : packets_.back().cts_ns;

	size_t keep = packets_.size();
	if (max_time_sec_ > 0) {
		const size_t wanted = (size_t)max_time_sec_ * 240 + 480;
		if (keep > wanted) {
			keep = wanted;
		}
	}
	if (keep < packets_.size()) {
		auto begin = packets_.begin() + (std::deque<PacketSample>::difference_type)(packets_.size() - keep);
		pending_.packets.assign(begin, packets_.end());
	} else {
		pending_.packets.assign(packets_.begin(), packets_.end());
	}
	anchor_valid_ = true;
}

void ReplayWatcher::OnSaved()
{
	const std::string replay_path = QueryLastReplayPath();

	if (replay_path.empty()) {
		blog(LOG_WARNING, "[obs-mouselog] replay saved but the file path is unknown");
		return;
	}

	Snapshot snapshot;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (anchor_valid_) {
			snapshot = pending_;
			pending_ = Snapshot{};
			anchor_valid_ = false;
		} else {
			/* Degraded fallback: the output signal was not reachable. The
			 * anchor is taken after muxing, so the alignment may be off by
			 * a few frames. */
			snapshot.qpc_ns = os_gettime_ns();
			snapshot.video_ns = obs_get_video_frame_time();
			snapshot.wall_ns = UnixTimeNs();
			snapshot.last_cts_ns = 0;
		}
	}

	if (!logger_->Active()) {
		blog(LOG_INFO, "[obs-mouselog] replay saved while logging is disabled; no sidecar written");
		return;
	}

	WriteSidecar(replay_path, snapshot);
}

void ReplayWatcher::WriteSidecar(const std::string &replay_path, const Snapshot &snap)
{
	const std::string replay_csv = logger_->WriteReplayCsv(replay_path, snap.qpc_ns);
	const std::string session_events = logger_->EventsPath();
	const std::string events_file = !replay_csv.empty() ? replay_csv : session_events;

	obs_data_t *data = obs_data_create();
	obs_data_set_int(data, "version", 1);
	obs_data_set_string(data, "replay", replay_path.c_str());
	if (!events_file.empty()) {
		obs_data_set_string(data, "events_file", events_file.c_str());
	}
	if (!session_events.empty()) {
		obs_data_set_string(data, "session_events_file", session_events.c_str());
	}
	obs_data_set_int(data, "window_end_qpc_ns", (long long)snap.qpc_ns);
	obs_data_set_string(data, "session_dir", logger_->SessionDir().c_str());
	obs_data_set_int(data, "created_unix_ns", (long long)UnixTimeNs());
	obs_data_set_int(data, "save_qpc_ns", (long long)snap.qpc_ns);
	obs_data_set_int(data, "save_video_time_ns", (long long)snap.video_ns);
	obs_data_set_int(data, "save_wall_unix_ns", (long long)snap.wall_ns);
	obs_data_set_int(data, "last_frame_cts_ns", (long long)snap.last_cts_ns);
	obs_data_set_int(data, "fps_num", (long long)logger_->FpsNum());
	obs_data_set_int(data, "fps_den", (long long)logger_->FpsDen());
	obs_data_set_int(data, "frame_interval_ns", (long long)obs_get_frame_interval_ns());
	obs_data_set_int(data, "max_time_sec", max_time_sec_);
	obs_data_set_string(data, "obs_version", obs_get_version_string());

	obs_data_array_t *array = obs_data_array_create();
	for (const PacketSample &sample : snap.packets) {
		obs_data_t *item = obs_data_create();
		obs_data_set_int(item, "pts", sample.pts);
		obs_data_set_int(item, "cts", (long long)sample.cts_ns);
		obs_data_array_push_back(array, item);
		obs_data_release(item);
	}
	obs_data_set_array(data, "video_packets", array);
	obs_data_array_release(array);

	std::string sidecar_path = replay_path + ".mouselog.json";
	bool ok = obs_data_save_json_safe(data, sidecar_path.c_str(), "tmp", "bak");

	if (!ok) {
		const std::string fallback = JoinPath(logger_->SessionDir(), FileNameOf(replay_path) + ".mouselog.json");
		ok = obs_data_save_json_safe(data, fallback.c_str(), "tmp", "bak");
		if (ok) {
			sidecar_path = fallback;
			blog(LOG_WARNING, "[obs-mouselog] could not write next to the video, wrote '%s' instead",
			     sidecar_path.c_str());
		}
	}

	obs_data_release(data);

	if (!ok) {
		blog(LOG_WARNING, "[obs-mouselog] failed to write sidecar for '%s'", replay_path.c_str());
		return;
	}

	last_sidecar_ = sidecar_path;
	blog(LOG_INFO, "[obs-mouselog] wrote '%s' (%zu video packets)", sidecar_path.c_str(), snap.packets.size());
	logger_->OnReplaySaved(replay_path, sidecar_path);
}

void ReplayWatcher::Shutdown()
{
	ReleaseOutput();
}

} // namespace ml
