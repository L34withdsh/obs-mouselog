#pragma once

#include "event.hpp"

#include <windows.h>

#include <atomic>
#include <future>
#include <memory>
#include <string>
#include <thread>

namespace ml {

class EventLogger;

class InputCapture {
public:
	explicit InputCapture(EventLogger *logger);
	~InputCapture();

	bool Start(const Settings &settings);
	void Stop();

private:
	void ThreadProc(std::shared_ptr<std::promise<bool>> ready);
	void HandleRawInput(HRAWINPUT hri);
	void HandleMouse(const RAWMOUSE &mouse, uint64_t t_ns);
	void HandleKeyboard(const RAWKEYBOARD &keyboard, uint64_t t_ns);
	void PollKeyboard();
	void UpdateForeground();
	bool ShouldLogInput(uint64_t t_ns);
	void Emit(const RawEvent &ev);

	static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
	LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

	EventLogger *logger_ = nullptr;
	Settings settings_;
	bool key_state_[256]{};
	bool poll_initialized_ = false;
	std::thread thread_;
	std::atomic<HWND> hwnd_{nullptr};
	std::atomic<bool> finished_{false};

	HWND fg_hwnd_ = nullptr;
	std::string fg_process_;
	bool fg_match_ = false;
	bool have_fg_state_ = false;
	bool last_fg_state_ = false;
	uint64_t last_fg_check_ns_ = 0;
};

} // namespace ml
