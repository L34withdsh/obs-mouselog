#include "settings.hpp"

#include "util.hpp"

#include <obs-module.h>

namespace ml {

std::string SettingsPath()
{
	char *path = obs_module_config_path("config.json");
	std::string result = path ? path : "";
	bfree(path);
	return result;
}

Settings LoadSettings()
{
	Settings s;
	s.log_dir = DefaultLogDir();
	s.game_exe = "KovaaK's-Win64-Shipping.exe";
	s.only_foreground = true;
	s.include_keyboard = true;
	s.auto_start = false;
	s.follow_replay_buffer = true;

	const std::string path = SettingsPath();
	if (!path.empty()) {
		obs_data_t *data = obs_data_create_from_json_file_safe(path.c_str(), "bak");
		if (data) {
			obs_data_set_default_string(data, "log_dir", s.log_dir.c_str());
			obs_data_set_default_string(data, "game_exe", s.game_exe.c_str());
			obs_data_set_default_bool(data, "only_foreground", true);
			obs_data_set_default_bool(data, "include_keyboard", true);
			obs_data_set_default_bool(data, "auto_start", false);
			obs_data_set_default_bool(data, "follow_replay_buffer", true);

			const char *log_dir = obs_data_get_string(data, "log_dir");
			const char *game_exe = obs_data_get_string(data, "game_exe");
			if (log_dir && *log_dir)
				s.log_dir = log_dir;
			if (game_exe)
				s.game_exe = game_exe;
			s.only_foreground = obs_data_get_bool(data, "only_foreground");
			s.include_keyboard = obs_data_get_bool(data, "include_keyboard");
			s.auto_start = obs_data_get_bool(data, "auto_start");
			s.follow_replay_buffer = obs_data_get_bool(data, "follow_replay_buffer");
			obs_data_release(data);
		}
	}

	/* Migrate the old default (%USERPROFILE%\Videos\obs-mouselog) to the new
	 * project folder without touching a user-chosen custom path. */
	const std::string legacy_dir = JoinPath(JoinPath(GetEnvVar("USERPROFILE"), "Videos"), "obs-mouselog");
	if (s.log_dir.empty() || (!legacy_dir.empty() && EqualsNoCase(s.log_dir, legacy_dir))) {
		s.log_dir = DefaultLogDir();
	}

	return s;
}

void SaveSettings(const Settings &s)
{
	const std::string path = SettingsPath();
	if (path.empty())
		return;

	const std::string directory = DirectoryOf(path);
	if (!directory.empty()) {
		EnsureDir(directory);
	}

	obs_data_t *data = obs_data_create();
	obs_data_set_string(data, "log_dir", s.log_dir.c_str());
	obs_data_set_string(data, "game_exe", s.game_exe.c_str());
	obs_data_set_bool(data, "only_foreground", s.only_foreground);
	obs_data_set_bool(data, "include_keyboard", s.include_keyboard);
	obs_data_set_bool(data, "auto_start", s.auto_start);
	obs_data_set_bool(data, "follow_replay_buffer", s.follow_replay_buffer);

	obs_data_save_json_safe(data, path.c_str(), "tmp", "bak");
	obs_data_release(data);
}

} // namespace ml
