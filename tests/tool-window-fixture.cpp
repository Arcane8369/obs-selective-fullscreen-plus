/*
 * tool-window-fixture.cpp —— 测试用「工具窗口」宿主
 *
 * 创建一个带 WS_EX_TOOLWINDOW 的可见顶层窗口并保持运行，用于在没有游戏的情况下
 * 端到端验证「放行工具窗口 → WGC 会话建立 → 合成输出」这条链路。
 *
 * 窗口内容为纯色 + 简单图案，便于肉眼确认抓到的不是黑帧。
 *
 * 用法：tool-window-fixture.exe [存活秒数，默认 60]
 *
 * 许可证：GPL-2.0-or-later
 */

#include <windows.h>
#include <cstdio>
#include <cstdlib>

namespace {

const wchar_t *kClass = L"SsfToolWindowFixture";
constexpr int kBrushSize = 96;

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	switch (msg) {
	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC dc = BeginPaint(hwnd, &ps);

		RECT rc;
		GetClientRect(hwnd, &rc);

		HBRUSH background = CreateSolidBrush(RGB(24, 32, 64));
		FillRect(dc, &rc, background);
		DeleteObject(background);

		/* 棋盘图案：抓到的画面若偏移或全黑，一眼能看出来 */
		for (int y = 0; y < rc.bottom; y += kBrushSize) {
			for (int x = 0; x < rc.right; x += kBrushSize) {
				const bool alt = ((x / kBrushSize) + (y / kBrushSize)) % 2 != 0;
				HBRUSH cell = CreateSolidBrush(alt ? RGB(220, 120, 40) : RGB(60, 160, 220));
				RECT r = {x, y, x + kBrushSize, y + kBrushSize};
				FillRect(dc, &r, cell);
				DeleteObject(cell);
			}
		}

		EndPaint(hwnd, &ps);
		return 0;
	}
	case WM_DESTROY:
		PostQuitMessage(0);
		return 0;
	default:
		return DefWindowProcW(hwnd, msg, wp, lp);
	}
}

} // namespace

int main(int argc, char **argv)
{
	const int seconds = argc > 1 ? atoi(argv[1]) : 60;

	HINSTANCE instance = GetModuleHandleW(nullptr);

	WNDCLASSEXW wc = {};
	wc.cbSize = sizeof(wc);
	wc.lpfnWndProc = wnd_proc;
	wc.hInstance = instance;
	wc.lpszClassName = kClass;
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	if (!RegisterClassExW(&wc)) {
		printf("FAIL: RegisterClassExW\n");
		return 1;
	}

	HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_OVERLAPPEDWINDOW, kClass,
				    L"ssf-tool-window-fixture", WS_OVERLAPPEDWINDOW, 120, 120, 640, 360,
				    nullptr, nullptr, instance, nullptr);
	if (!hwnd) {
		printf("FAIL: CreateWindowExW\n");
		return 1;
	}

	ShowWindow(hwnd, SW_SHOW);
	UpdateWindow(hwnd);

	const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
	printf("hwnd=%p exstyle=0x%08llX tool_window=%s\n", (void *)hwnd,
	       (unsigned long long)ex, (ex & WS_EX_TOOLWINDOW) ? "yes" : "no");
	printf("running for %d second(s)\n", seconds);
	fflush(stdout);

	const DWORD end = GetTickCount() + (DWORD)seconds * 1000;
	MSG msg;
	while (GetTickCount() < end) {
		while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
			if (msg.message == WM_QUIT) {
				DestroyWindow(hwnd);
				return 0;
			}
			TranslateMessage(&msg);
			DispatchMessageW(&msg);
		}
		Sleep(20);
	}

	DestroyWindow(hwnd);
	printf("done\n");
	return 0;
}
