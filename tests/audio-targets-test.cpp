/*
 * audio-targets-test.cpp —— 「应用名 → 进程」解析的独立自测
 *
 * 不依赖 OBS、不碰 WASAPI，只验证规则匹配与根 PID 归约。
 * 造数据的方式：把自己再派生一份（同名 exe、父进程是本进程），
 * 于是「同一个 exe 名命中两个进程」这种情况是确定出现的。
 *
 * 判据：
 *   1. 未归约时应看到 2 个命中（父 + 子）
 *   2. 归约后只剩 1 个，且 pid 是本进程
 *   3. exclude 生效时 0 个
 *   4. include 为空时 0 个
 *   5. 不区分大小写
 *
 * 构建：cmake --build build/release --config Release --target audio-targets-test
 * 运行：build/release/Release/audio-targets-test.exe
 */

#include "audio-targets.h"

#include <windows.h>

#include <cstdio>
#include <string>

namespace {

int g_failures = 0;

void check(bool ok, const char *what)
{
	std::printf("  %-46s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok)
		++g_failures;
}

std::wstring exe_path()
{
	wchar_t buffer[32768];
	const DWORD size = GetModuleFileNameW(nullptr, buffer, (DWORD)std::size(buffer));
	return std::wstring(buffer, size);
}

std::wstring base_name(const std::wstring &path)
{
	const size_t slash = path.find_last_of(L"\\/");
	return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

std::wstring upper(std::wstring text)
{
	for (wchar_t &c : text)
		c = (wchar_t)towupper(c);
	return text;
}

/* 派生一个同名子进程，存活 3 秒后自己退出 */
HANDLE spawn_child()
{
	std::wstring command = L"\"" + exe_path() + L"\" --child";
	std::wstring mutable_command = command;

	STARTUPINFOW startup = {};
	startup.cb = sizeof(startup);
	PROCESS_INFORMATION info = {};

	if (!CreateProcessW(nullptr, mutable_command.data(), nullptr, nullptr, FALSE, 0, nullptr,
			    nullptr, &startup, &info))
		return nullptr;

	CloseHandle(info.hThread);
	return info.hProcess; /* 测试结束时 TerminateProcess 掉 */
}

} // namespace

int main(int argc, char **argv)
{
	if (argc > 1) {
		/* 子进程：安静地活 3 秒，给父进程留出快照的时间 */
		Sleep(3000);
		return 0;
	}

	const std::wstring self = base_name(exe_path());
	std::printf("self: %ls (pid %lu)\n", self.c_str(), (unsigned long)GetCurrentProcessId());

	const HANDLE child = spawn_child();
	if (!child) {
		std::printf("CreateProcess failed: %lu\n", (unsigned long)GetLastError());
		return 2;
	}
	Sleep(300); /* 让子进程在快照里可见 */

	AudioFilter filter;
	filter.include.push_back(self);
	const std::vector<AudioTarget> raw = resolve_audio_targets(filter, false);
	const std::vector<AudioTarget> roots = resolve_audio_targets(filter);

	std::printf("\n=== 1. 同名父子进程 ===\n");
	std::printf("  raw=%u roots=%u\n", (unsigned)raw.size(), (unsigned)roots.size());
	check(raw.size() == 2, "raw hits == 2 (self + child)");
	check(roots.size() == 1, "roots == 1 after parent-chain reduction");
	check(roots.size() == 1 && roots[0].pid == GetCurrentProcessId(), "root is this process");

	std::printf("\n=== 2. exclude 生效 ===\n");
	filter.exclude.push_back(self);
	check(resolve_audio_targets(filter, false).empty(), "exclude removes every hit");
	filter.exclude.clear();

	std::printf("\n=== 3. include 为空 ===\n");
	{
		AudioFilter empty;
		check(resolve_audio_targets(empty).empty(), "empty include captures nothing");
	}

	std::printf("\n=== 4. 名字不存在 ===\n");
	{
		AudioFilter missing;
		missing.include.push_back(L"definitely-not-a-real-exe.exe");
		check(resolve_audio_targets(missing).empty(), "unknown exe matches nothing");
	}

	std::printf("\n=== 5. 大小写不敏感 ===\n");
	{
		AudioFilter upper_filter;
		upper_filter.include.push_back(upper(self));
		const auto list = resolve_audio_targets(upper_filter);
		check(list.size() == 1, "upper-case exe name still matches");
	}

	TerminateProcess(child, 0);
	CloseHandle(child);

	std::printf("\nRESULT: %s\n", g_failures ? "FAIL" : "PASS");
	return g_failures ? 1 : 0;
}
