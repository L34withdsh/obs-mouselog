#include "dock.hpp"
#include "event-log.hpp"
#include "input-capture.hpp"
#include "replay-watch.hpp"
#include "settings.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <util/base.h>
#include <util/platform.h>

#include <atomic>
#include <memory>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("obs-mouselog", "en-US")

static ml::Settings g_settings;
static ml::EventLogger g_logger;
static std::unique_ptr<ml::InputCapture> g_capture;
static ml::ReplayWatcher *g_watcher = nullptr;
static ml::Dock *g_dock = nullptr;
static obs_hotkey_id g_hotkey_toggle = OBS_INVALID_HOTKEY_ID;
static obs_hotkey_id g_hotkey_marker = OBS_INVALID_HOTKEY_ID;
static std::atomic<bool> g_ui_scheduled{false};
static std::atomic<bool> g_logging_by_buffer{false};

static void OnFinishedLoading();

static void StartLogging(bool from_buffer = false)
{
	g_logging_by_buffer.store(false, std::memory_order_relaxed);

	if (g_logger.Active()) {
		return;
	}

	obs_video_info ovi{};
	uint32_t fps_num = 60;
	uint32_t fps_den = 1;
	if (obs_get_video_info(&ovi)) {
		fps_num = ovi.fps_num;
		fps_den = ovi.fps_den;
	}

	if (!g_logger.Start(g_settings, fps_num, fps_den)) {
		blog(LOG_WARNING, "[obs-mouselog] could not start a logging session");
		return;
	}

	if (!g_capture || !g_capture->Start(g_settings)) {
		blog(LOG_WARNING, "[obs-mouselog] raw input capture unavailable; closing the session");
		if (g_capture) {
			g_capture->Stop();
		}
		g_logger.Stop();
		return;
	}

	g_logging_by_buffer.store(from_buffer, std::memory_order_relaxed);
}

static void StopLogging()
{
	g_logging_by_buffer.store(false, std::memory_order_relaxed);

	if (g_capture) {
		g_capture->Stop();
	}
	g_logger.Stop();
}

static void HotkeyToggle(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);

	if (!pressed) {
		return;
	}

	if (g_logger.Active()) {
		StopLogging();
	} else {
		StartLogging();
	}

	if (g_dock) {
		g_dock->Refresh();
	}
}

static void HotkeyMarker(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);

	if (pressed) {
		g_logger.PushMarker();
	}
}

static void OnFinishedLoading()
{
	g_ui_scheduled.store(true);

	if (g_watcher) {
		g_watcher->ConnectOutput();
	}

	if (!g_dock) {
		ml::DockCallbacks callbacks;
		callbacks.start = []() { StartLogging(false); };
		callbacks.stop = StopLogging;
		callbacks.save_replay = []() { obs_frontend_replay_buffer_save(); };
		callbacks.settings_changed = []() {
			ml::SaveSettings(g_settings);
			if (g_settings.follow_replay_buffer) {
				if (obs_frontend_replay_buffer_active() && !g_logger.Active()) {
					StartLogging(true);
				}
			} else if (g_logging_by_buffer.load(std::memory_order_relaxed)) {
				StopLogging();
			}
		};

		g_dock = new ml::Dock(&g_logger, g_watcher, &g_settings, callbacks);
		obs_frontend_add_dock_by_id("obs-mouselog-dock", obs_module_text("Dock.Title"), g_dock);
	}

	if (g_settings.auto_start && !g_settings.follow_replay_buffer) {
		StartLogging(false);
	}
}

static void FrontendEvent(enum obs_frontend_event event, void *data)
{
	UNUSED_PARAMETER(data);

	switch (event) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
		OnFinishedLoading();
		break;
	case OBS_FRONTEND_EVENT_REPLAY_BUFFER_STARTED:
		if (g_watcher) {
			g_watcher->ConnectOutput();
		}
		if (g_settings.follow_replay_buffer && !g_logger.Active()) {
			StartLogging(true);
		}
		break;
	case OBS_FRONTEND_EVENT_REPLAY_BUFFER_STOPPED:
		if (g_settings.follow_replay_buffer && g_logging_by_buffer.load(std::memory_order_relaxed)) {
			StopLogging();
		}
		break;
	case OBS_FRONTEND_EVENT_REPLAY_BUFFER_SAVED:
		if (g_watcher) {
			g_watcher->OnSavedFromFrontend();
		}
		break;
	case OBS_FRONTEND_EVENT_EXIT:
		StopLogging();
		break;
	default:
		break;
	}
}

/* Safety net for the case where the frontend event callback could not be
 * installed during module load (for example when the frontend API is not set
 * up yet). The graphics thread ticks even before the main window is shown. */
static void DeferredInit(void *param, float seconds)
{
	UNUSED_PARAMETER(param);

	if (g_ui_scheduled.load(std::memory_order_acquire)) {
		return;
	}

	/* Let OBS finish constructing its main window before we add a dock. */
	static float elapsed = 0.0f;
	elapsed += seconds;
	if (elapsed < 2.0f) {
		return;
	}

	if (!obs_frontend_get_main_window()) {
		return;
	}

	g_ui_scheduled.store(true, std::memory_order_release);
	obs_queue_task(OBS_TASK_UI, [](void *) { OnFinishedLoading(); }, nullptr, false);
}

bool obs_module_load(void)
{
	g_settings = ml::LoadSettings();
	g_watcher = new ml::ReplayWatcher(&g_logger);
	g_capture = std::make_unique<ml::InputCapture>(&g_logger);

	obs_frontend_add_event_callback(FrontendEvent, nullptr);
	obs_add_tick_callback(DeferredInit, nullptr);

	g_hotkey_toggle =
		obs_hotkey_register_frontend("mouselog_toggle", obs_module_text("Hotkey.Toggle"), HotkeyToggle, nullptr);
	g_hotkey_marker =
		obs_hotkey_register_frontend("mouselog_marker", obs_module_text("Hotkey.Marker"), HotkeyMarker, nullptr);

	blog(LOG_INFO, "[obs-mouselog] loaded (OBS %s)", obs_get_version_string());
	return true;
}

void obs_module_unload(void)
{
	StopLogging();

	obs_remove_tick_callback(DeferredInit, nullptr);

	if (g_watcher) {
		/* The queued UI tasks hold this pointer; OBS tears the plugin down only
		 * during shutdown, so intentionally leak the watcher instead of risking
		 * a task running against a freed object. */
		g_watcher->Shutdown();
		g_watcher = nullptr;
	}
	g_capture.reset();

	blog(LOG_INFO, "[obs-mouselog] unloaded");
}

MODULE_EXPORT const char *obs_module_name(void)
{
	return obs_module_text("Name");
}

MODULE_EXPORT const char *obs_module_description(void)
{
	return obs_module_text("Description");
}
