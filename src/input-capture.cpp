#include "input-capture.hpp"

#include "event-log.hpp"
#include "util.hpp"

#include <obs-module.h>

#include <chrono>
#include <cstring>

namespace ml {

namespace {

std::string ProcessNameForWindow(HWND hwnd)
{
	DWORD pid = 0;
	GetWindowThreadProcessId(hwnd, &pid);
	if (!pid)
		return std::string();

	HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (!proc)
		return std::string();

	wchar_t buf[1024];
	DWORD size = (DWORD)(sizeof(buf) / sizeof(buf[0]));
	const bool ok = QueryFullProcessImageNameW(proc, 0, buf, &size) != 0;
	CloseHandle(proc);

	if (!ok)
		return std::string();

	const std::wstring path(buf, size);
	const size_t pos = path.find_last_of(L"\\/");
	const std::wstring name = (pos == std::wstring::npos) ? path : path.substr(pos + 1);
	return LowerAscii(WideToUtf8(name));
}

const int kPollKeys[] = {
	'R', 'W', 'A', 'S', 'D', 'Q', 'E', 'F', 'G', 'H', 'J', 'K', 'L', 'M',
	'N', 'B', 'V', 'C', 'X', 'Z', 'T', 'Y', 'U', 'I', 'O', 'P',
	'1', '2', '3', '4', '5', '6', '7', '8', '9', '0',
	VK_SPACE, VK_LSHIFT, VK_RSHIFT, VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU,
	VK_TAB, VK_ESCAPE, VK_RETURN, VK_BACK,
	VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT,
	VK_F1, VK_F2, VK_F3, VK_F4, VK_F5, VK_F6, VK_F7, VK_F8, VK_F9, VK_F10, VK_F11, VK_F12,
};

} // namespace

InputCapture::InputCapture(EventLogger *logger) : logger_(logger) {}

InputCapture::~InputCapture()
{
	Stop();
}

bool InputCapture::Start(const Settings &settings)
{
	if (thread_.joinable()) {
		if (hwnd_.load()) {
			return true;
		}
		if (finished_.load()) {
			thread_.join();
		} else {
			return false;
		}
	}

	settings_ = settings;
	hwnd_.store(nullptr);
	finished_.store(false);
	fg_hwnd_ = nullptr;
	fg_process_.clear();
	fg_match_ = false;
	have_fg_state_ = false;
	last_fg_state_ = false;
	last_fg_check_ns_ = 0;

	auto ready = std::make_shared<std::promise<bool>>();
	std::future<bool> future = ready->get_future();
	thread_ = std::thread(&InputCapture::ThreadProc, this, ready);

	if (future.wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
		blog(LOG_WARNING, "[obs-mouselog] raw input window creation timed out");
		return false;
	}

	const bool ok = future.get();
	if (!ok) {
		blog(LOG_WARNING, "[obs-mouselog] raw input capture could not be started");
	}
	return ok;
}

void InputCapture::Stop()
{
	if (!thread_.joinable()) {
		return;
	}

	/* Give a starting thread a moment to publish its window. */
	for (int i = 0; i < 100 && !hwnd_.load(); ++i) {
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
		if (!thread_.joinable()) {
			break;
		}
	}

	HWND hwnd = hwnd_.load();
	if (hwnd) {
		PostMessageW(hwnd, WM_CLOSE, 0, 0);
	}
	thread_.join();
	hwnd_.store(nullptr);
}

void InputCapture::ThreadProc(std::shared_ptr<std::promise<bool>> ready)
{
	struct FinishGuard {
		std::atomic<bool> &flag;
		~FinishGuard() { flag.store(true); }
	} finish_guard{finished_};

	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);

	const wchar_t *kClassName = L"ObsMouseLogRawInputWindow";

	WNDCLASSEXW wc{};
	wc.cbSize = sizeof(wc);
	wc.lpfnWndProc = &InputCapture::WndProc;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.lpszClassName = kClassName;
	RegisterClassExW(&wc);

	/* A hidden top-level window (not HWND_MESSAGE) is the most compatible
	 * target for RIDEV_INPUTSINK raw input across Windows versions. */
	HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, kClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
				    wc.hInstance, this);
	if (!hwnd) {
		ready->set_value(false);
		return;
	}

	RAWINPUTDEVICE devices[2]{};
	devices[0].usUsagePage = 0x01;
	devices[0].usUsage = 0x02; /* mouse */
	devices[0].dwFlags = RIDEV_INPUTSINK;
	devices[0].hwndTarget = hwnd;

	/* Keyboard is polled with GetAsyncKeyState instead of raw input:
	 * Windows does not reliably deliver raw keyboard events to a background
	 * INPUTSINK window while a game holds the foreground. */
	const UINT device_count = 1;

	if (!RegisterRawInputDevices(devices, device_count, sizeof(RAWINPUTDEVICE))) {
		DestroyWindow(hwnd);
		ready->set_value(false);
		return;
	}

	hwnd_.store(hwnd);
	SetTimer(hwnd, 1, 200, nullptr);
	ready->set_value(true);

	MSG msg;
	bool quit = false;
	while (!quit) {
		while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
			if (msg.message == WM_QUIT) {
				quit = true;
				break;
			}
			TranslateMessage(&msg);
			DispatchMessageW(&msg);
		}
		if (quit) {
			break;
		}
		PollKeyboard();
		MsgWaitForMultipleObjectsEx(0, nullptr, 4, QS_ALLINPUT, 0);
	}

	KillTimer(hwnd, 1);

	RAWINPUTDEVICE remove[2]{};
	remove[0].usUsagePage = 0x01;
	remove[0].usUsage = 0x02;
	remove[0].dwFlags = RIDEV_REMOVE;
	remove[0].hwndTarget = nullptr;
	RegisterRawInputDevices(remove, 1, sizeof(RAWINPUTDEVICE));

	hwnd_.store(nullptr);
}

LRESULT CALLBACK InputCapture::WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
	InputCapture *self = nullptr;
	if (msg == WM_NCCREATE) {
		auto *create = reinterpret_cast<CREATESTRUCTW *>(lparam);
		self = static_cast<InputCapture *>(create->lpCreateParams);
		SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
	} else {
		self = reinterpret_cast<InputCapture *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
	}

	if (self) {
		return self->HandleMessage(hwnd, msg, wparam, lparam);
	}
	return DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT InputCapture::HandleMessage(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
	switch (msg) {
	case WM_INPUT:
		HandleRawInput(reinterpret_cast<HRAWINPUT>(lparam));
		return 0;
	case WM_TIMER:
		UpdateForeground();
		return 0;
	case WM_CLOSE:
		DestroyWindow(hwnd);
		return 0;
	case WM_DESTROY:
		PostQuitMessage(0);
		return 0;
	default:
		break;
	}

	return DefWindowProcW(hwnd, msg, wparam, lparam);
}

void InputCapture::HandleRawInput(HRAWINPUT hri)
{
	const uint64_t t_ns = os_gettime_ns();

	RAWINPUT raw{};
	UINT size = sizeof(raw);
	const UINT got = GetRawInputData(hri, RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER));
	if (got == (UINT)-1 || got != size) {
		return;
	}

	if (raw.header.dwType == RIM_TYPEMOUSE) {
		if (!ShouldLogInput(t_ns)) {
			return;
		}
		HandleMouse(raw.data.mouse, t_ns);
	} else if (raw.header.dwType == RIM_TYPEKEYBOARD) {
		if (!settings_.include_keyboard || !ShouldLogInput(t_ns)) {
			return;
		}
		HandleKeyboard(raw.data.keyboard, t_ns);
	}
}

void InputCapture::HandleMouse(const RAWMOUSE &mouse, uint64_t t_ns)
{
	const bool absolute = (mouse.usFlags & MOUSE_MOVE_ABSOLUTE) != 0;

	if (mouse.lLastX != 0 || mouse.lLastY != 0 || absolute) {
		RawEvent ev;
		ev.t_ns = t_ns;
		ev.kind = EventKind_Move;
		ev.dx = mouse.lLastX;
		ev.dy = mouse.lLastY;
		ev.flags = absolute ? 1 : 0;
		Emit(ev);
	}

	struct ButtonMapping {
		USHORT down;
		USHORT up;
		uint16_t code;
	};

	static const ButtonMapping kButtons[] = {
		{RI_MOUSE_LEFT_BUTTON_DOWN, RI_MOUSE_LEFT_BUTTON_UP, MouseButton_Left},
		{RI_MOUSE_RIGHT_BUTTON_DOWN, RI_MOUSE_RIGHT_BUTTON_UP, MouseButton_Right},
		{RI_MOUSE_MIDDLE_BUTTON_DOWN, RI_MOUSE_MIDDLE_BUTTON_UP, MouseButton_Middle},
		{RI_MOUSE_BUTTON_4_DOWN, RI_MOUSE_BUTTON_4_UP, MouseButton_X1},
		{RI_MOUSE_BUTTON_5_DOWN, RI_MOUSE_BUTTON_5_UP, MouseButton_X2},
	};

	for (const ButtonMapping &mapping : kButtons) {
		int32_t value = -1;
		if (mouse.usButtonFlags & mapping.down) {
			value = 1;
		} else if (mouse.usButtonFlags & mapping.up) {
			value = 0;
		}
		if (value < 0) {
			continue;
		}

		RawEvent ev;
		ev.t_ns = t_ns;
		ev.kind = EventKind_Button;
		ev.code = mapping.code;
		ev.value = value;
		ev.dx = mouse.lLastX;
		ev.dy = mouse.lLastY;
		ev.flags = mouse.usButtonFlags;
		Emit(ev);
	}

	if (mouse.usButtonFlags & RI_MOUSE_WHEEL) {
		RawEvent ev;
		ev.t_ns = t_ns;
		ev.kind = EventKind_Wheel;
		ev.code = 1;
		ev.value = (int32_t)(SHORT)mouse.usButtonData;
		ev.dx = mouse.lLastX;
		ev.dy = mouse.lLastY;
		ev.flags = mouse.usButtonFlags;
		Emit(ev);
	}

	if (mouse.usButtonFlags & RI_MOUSE_HWHEEL) {
		RawEvent ev;
		ev.t_ns = t_ns;
		ev.kind = EventKind_Wheel;
		ev.code = 2;
		ev.value = (int32_t)(SHORT)mouse.usButtonData;
		ev.dx = mouse.lLastX;
		ev.dy = mouse.lLastY;
		ev.flags = mouse.usButtonFlags;
		Emit(ev);
	}
}

void InputCapture::HandleKeyboard(const RAWKEYBOARD &keyboard, uint64_t t_ns)
{
	uint16_t code = keyboard.MakeCode;
	if (keyboard.Flags & RI_KEY_E0) {
		code = (uint16_t)(code | 0x100);
	}
	if (keyboard.Flags & RI_KEY_E1) {
		code = (uint16_t)(code | 0x200);
	}

	const bool down = (keyboard.Flags & RI_KEY_BREAK) == 0;

	RawEvent ev;
	ev.t_ns = t_ns;
	ev.kind = EventKind_Key;
	ev.code = code;
	ev.value = down ? 1 : 0;
	ev.flags = keyboard.Flags;
	Emit(ev);
}

void InputCapture::PollKeyboard()
{
	if (!settings_.include_keyboard) {
		return;
	}

	const uint64_t now = os_gettime_ns();
	const bool logging = ShouldLogInput(now);

	for (int vk : kPollKeys) {
		const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
		if (!poll_initialized_) {
			key_state_[vk] = down;
			continue;
		}
		if (down == key_state_[vk]) {
			continue;
		}

		key_state_[vk] = down;
		if (!logging) {
			continue;
		}

		UINT scancode = MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_VSC);
		if (!scancode) {
			scancode = (UINT)vk;
		}

		RawEvent ev;
		ev.t_ns = now;
		ev.kind = EventKind_Key;
		ev.code = (uint16_t)scancode;
		ev.value = down ? 1 : 0;
		ev.flags = 0;
		Emit(ev);
	}

	poll_initialized_ = true;
}

bool InputCapture::ShouldLogInput(uint64_t t_ns)
{
	if (!settings_.only_foreground) {
		return true;
	}

	if (t_ns - last_fg_check_ns_ > 20000000ULL) {
		last_fg_check_ns_ = t_ns;
		UpdateForeground();
	}
	return last_fg_state_;
}

void InputCapture::UpdateForeground()
{
	HWND foreground = GetForegroundWindow();
	bool match = false;

	if (foreground) {
		if (foreground != fg_hwnd_) {
			fg_hwnd_ = foreground;
			fg_process_ = ProcessNameForWindow(foreground);
			fg_match_ = settings_.game_exe.empty() || EqualsNoCase(fg_process_, settings_.game_exe);
		}
		match = fg_match_;
	} else {
		fg_hwnd_ = nullptr;
		fg_process_.clear();
		fg_match_ = false;
	}

	if (have_fg_state_ && match == last_fg_state_) {
		return;
	}

	have_fg_state_ = true;
	last_fg_state_ = match;
	logger_->PushFocus(match);
}

void InputCapture::Emit(const RawEvent &ev)
{
	logger_->Push(ev);
}

} // namespace ml
