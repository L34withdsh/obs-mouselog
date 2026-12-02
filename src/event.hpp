#pragma once

#include <cstdint>
#include <string>

namespace ml {

enum EventKind : uint8_t {
	EventKind_Move = 'm',
	EventKind_Button = 'b',
	EventKind_Wheel = 'w',
	EventKind_Key = 'k',
	EventKind_Focus = 'f',
	EventKind_Marker = 'x',
};

enum MouseButtonCode : uint16_t {
	MouseButton_Left = 1,
	MouseButton_Right = 2,
	MouseButton_Middle = 3,
	MouseButton_X1 = 4,
	MouseButton_X2 = 5,
};

struct RawEvent {
	uint64_t t_ns = 0;
	uint8_t kind = 0;
	uint16_t code = 0;
	int32_t value = 0;
	int32_t dx = 0;
	int32_t dy = 0;
	uint16_t flags = 0;
};

struct Settings {
	std::string game_exe;
	std::string log_dir;
	bool only_foreground = true;
	bool include_keyboard = true;
	bool auto_start = false;
	bool follow_replay_buffer = true;
};

} // namespace ml
