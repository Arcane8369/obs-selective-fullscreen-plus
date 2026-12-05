/*
 * enum-test.cpp —— 窗口枚举放行逻辑的独立验证（纯 Win32，不依赖 OBS，不依赖游戏）
 *
 * 目的：证明"放行工具窗口"只改变了一件事——WS_EX_TOOLWINDOW 的顶层窗口
 * 能否被 scan() 看到；其余三类（不可见 / WS_CHILD / 零面积）保持不变。
 *
 * 做法：本进程自己创建两个真实顶层窗口，一个带 WS_EX_TOOLWINDOW，一个不带，
 * 然后用同一份规则分别以 allow=false / allow=true 扫描，比较结果。
 *
 * 许可证：GPL-2.0-or-later
 */

#include "window-tracker.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

const wchar_t *kClass = L"SsfEnumTestWindow";

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	return DefWindowProcW(hwnd, msg, wp, lp);
}

HWND make_window(bool tool_window)
{
	HINSTANCE instance = GetModuleHandleW(nullptr);

	WNDCLASSEXW wc = {};
	wc.cbSize = sizeof(wc);
	wc.lpfnWndProc = wnd_proc;
	wc.hInstance = instance;
	wc.lpszClassName = kClass;
	RegisterClassExW(&wc); /* 重复注册会失败，忽略即可 */

	DWORD ex_style = WS_EX_OVERLAPPEDWINDOW;
	if (tool_window)
		ex_style |= WS_EX_TOOLWINDOW;

	HWND hwnd = CreateWindowExW(ex_style, kClass, L"ssf-enum-test", WS_OVERLAPPEDWINDOW, 80,
				    80, 400, 300, nullptr, nullptr, instance, nullptr);
	if (hwnd)
		ShowWindow(hwnd, SW_SHOWNOACTIVATE);
	return hwnd;
}

void pump(DWORD milliseconds)
{
	const DWORD end = GetTickCount() + milliseconds;
	MSG msg;
	while (GetTickCount() < end) {
		while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
			TranslateMessage(&msg);
			DispatchMessageW(&msg);
		}
		Sleep(10);
	}
}

size_t count_for_executable(const std::vector<std::wstring> &names, const wchar_t *target)
{
	size_t n = 0;
	for (const std::wstring &name : names)
		if (name == target)
			++n;
	return n;
}

} // namespace

int main()
{
	HWND normal = make_window(false);
	HWND tool = make_window(true);
	if (!normal || !tool) {
		printf("FAIL: could not create test windows\n");
		return 1;
	}
	pump(300);

	std::vector<MonitorInfo> monitors = enumerate_monitors();
	RECT monitor_rect = {};
	if (!monitors.empty())
		monitor_rect = monitors[0].rect;

	WindowTracker tracker;
	std::vector<FilterRule> rules;
	rules.push_back({L"enum-test.exe", L""});
	tracker.set_filter(rules, false);

	tracker.set_allow_tool_windows(false);
	const std::vector<TrackedWindow> off = tracker.scan(monitor_rect);
	tracker.set_allow_tool_windows(true);
	const std::vector<TrackedWindow> on = tracker.scan(monitor_rect);

	printf("=== 1. scan() with rule enum-test.exe ===\n");
	printf("  allow_tool_windows = 0 : %zu window(s)\n", off.size());
	printf("  allow_tool_windows = 1 : %zu window(s)\n", on.size());

	bool tool_visible_when_on = false;
	for (const TrackedWindow &w : on)
		if (w.hwnd == tool)
			tool_visible_when_on = true;
	bool tool_hidden_when_off = true;
	for (const TrackedWindow &w : off)
		if (w.hwnd == tool)
			tool_hidden_when_off = false;

	printf("  tool window rejected while off : %s\n", tool_hidden_when_off ? "yes" : "NO");
	printf("  tool window accepted while on  : %s\n", tool_visible_when_on ? "yes" : "NO");
	printf("  normal window still present    : %s\n",
	       (off.size() == 1 && on.size() == 2) ? "yes" : "see counts");

	/* ---- 2. 组合框数据源：enumerate_window_executables ---- */
	const std::vector<std::wstring> exes_off = enumerate_window_executables(false);
	const std::vector<std::wstring> exes_on = enumerate_window_executables(true);
	printf("\n=== 2. enumerate_window_executables() ===\n");
	printf("  off : %zu process(es)\n", exes_off.size());
	printf("  on  : %zu process(es)\n", exes_on.size());

	/* ---- 3. 桌面真实差异：当前可见的顶层工具窗口数量 ---- */
	size_t tool_windows_on_desktop = 0;
	HWND hwnd = nullptr;
	while ((hwnd = FindWindowExW(nullptr, hwnd, nullptr, nullptr)) != nullptr) {
		if (!IsWindowVisible(hwnd))
			continue;
		if (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD)
			continue;
		if (!(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW))
			continue;
		RECT rect;
		if (!GetWindowRect(hwnd, &rect) || rect.right <= rect.left || rect.bottom <= rect.top)
			continue;
		++tool_windows_on_desktop;
	}
	printf("\n=== 3. desktop snapshot ===\n");
	printf("  visible top-level tool windows now: %zu\n", tool_windows_on_desktop);

	const bool pass = tool_hidden_when_off && tool_visible_when_on && off.size() == 1 && on.size() == 2 &&
			  count_for_executable(exes_on, L"enum-test.exe") == 1;

	printf("\n%s\n", pass ? "RESULT: PASS" : "RESULT: FAIL");

	DestroyWindow(tool);
	DestroyWindow(normal);
	return pass ? 0 : 2;
}
