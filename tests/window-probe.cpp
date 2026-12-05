/*
 * window-probe.cpp —— 列出匹配指定标题子串的顶层窗口及其关键属性
 *
 * 用于核对目标窗口是否存在于当前桌面，以及 ExStyle 是否包含 WS_EX_TOOLWINDOW。
 *
 * 用法：window-probe.exe [标题子串，默认 UIPlatform]
 *
 * 许可证：GPL-2.0-or-later
 */

#include <windows.h>

#include <cstdio>
#include <cwchar>
#include <string>

namespace {

std::wstring process_name(DWORD pid)
{
	HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (!process)
		return L"(?)";

	wchar_t buffer[1024];
	DWORD length = (DWORD)(sizeof(buffer) / sizeof(buffer[0]));
	std::wstring result = L"(?)";
	if (QueryFullProcessImageNameW(process, 0, buffer, &length)) {
		result.assign(buffer, length);
		const size_t pos = result.find_last_of(L"\\/");
		if (pos != std::wstring::npos)
			result = result.substr(pos + 1);
	}
	CloseHandle(process);
	return result;
}

bool g_found = false;

BOOL CALLBACK on_window(HWND hwnd, LPARAM param)
{
	const std::wstring *needle = reinterpret_cast<const std::wstring *>(param);

	wchar_t title[512] = {};
	GetWindowTextW(hwnd, title, 512);
	if (!*title)
		return TRUE;

	if (!needle->empty() && std::wstring(title).find(*needle) == std::wstring::npos)
		return TRUE;

	wchar_t cls[256] = {};
	GetClassNameW(hwnd, cls, 256);

	DWORD pid = 0;
	GetWindowThreadProcessId(hwnd, &pid);

	RECT rect = {};
	const bool has_rect = GetWindowRect(hwnd, &rect) != FALSE;
	const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
	const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);

	g_found = true;
	printf("hwnd      : 0x%08llX\n", (unsigned long long)(uintptr_t)hwnd);
	printf("title     : %ls\n", title);
	printf("class     : %ls\n", cls);
	printf("process   : %ls (pid=%lu)\n", process_name(pid).c_str(), (unsigned long)pid);
	printf("visible   : %s\n", IsWindowVisible(hwnd) ? "yes" : "no");
	printf("style     : 0x%08llX  child=%s\n", (unsigned long long)style,
	       (style & WS_CHILD) ? "yes" : "no");
	printf("exstyle   : 0x%08llX  tool_window=%s topmost=%s\n", (unsigned long long)ex,
	       (ex & WS_EX_TOOLWINDOW) ? "yes" : "no", (ex & WS_EX_TOPMOST) ? "yes" : "no");
	if (has_rect)
		printf("rect      : %ld,%ld %ldx%ld\n", rect.left, rect.top,
		       rect.right - rect.left, rect.bottom - rect.top);
	printf("----------------------------------------\n");
	return TRUE;
}

} // namespace

int main(int argc, char **argv)
{
	std::wstring needle = L"UIPlatform";
	if (argc > 1) {
		wchar_t wide[256] = {};
		MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, wide, 256);
		needle = wide;
	}

	printf("=== top-level windows whose title contains \"%ls\" ===\n", needle.c_str());
	EnumWindows(on_window, reinterpret_cast<LPARAM>(&needle));
	if (!g_found)
		printf("(none)\n");
	return g_found ? 0 : 1;
}
