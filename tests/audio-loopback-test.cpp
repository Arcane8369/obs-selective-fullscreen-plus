/*
 * audio-loopback-test.cpp —— 进程回环采集的独立验证
 *
 * 只验证 process-audio（WASAPI 那一段）：激活、异步状态机、GetBuffer、环形缓冲。
 * 不涉及 OBS 源、不涉及混音，因此可以在不启动 OBS 的情况下跑。
 *
 * 做法：自己写一个很轻的 WAV（正弦，振幅 0.05），交给 powershell 的
 * SoundPlayer 循环播放，然后按它的 PID 开一路进程回环，读 2 秒数据。
 *
 * 判据：会话进入 running、读到的帧数 > 0、峰值 > 0.001。
 *
 * 构建：cmake --build build/release --config Release --target audio-loopback-test
 * 运行：PATH 里要有 OBS 的 bin/64bit（需要 obs.dll）
 */

#include "process-audio.h"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {

constexpr DWORD RATE = 48000;
constexpr WORD CHANNELS = 2;

std::wstring temp_wav()
{
	wchar_t dir[MAX_PATH];
	GetTempPathW(MAX_PATH, dir);
	return std::wstring(dir) + L"ssf-audio-test.wav";
}

bool write_tone(const std::wstring &path, double seconds, double amplitude)
{
	FILE *file = _wfopen(path.c_str(), L"wb");
	if (!file)
		return false;

	const DWORD frames = (DWORD)(RATE * seconds);
	const DWORD data_bytes = frames * CHANNELS * sizeof(int16_t);
	const DWORD riff_size = 36 + data_bytes;

	fwrite("RIFF", 1, 4, file);
	fwrite(&riff_size, 4, 1, file);
	fwrite("WAVEfmt ", 1, 8, file);
	const DWORD fmt_size = 16;
	const WORD format = 1; /* PCM */
	const WORD bits = 16;
	const DWORD byte_rate = RATE * CHANNELS * sizeof(int16_t);
	const WORD block_align = CHANNELS * sizeof(int16_t);
	fwrite(&fmt_size, 4, 1, file);
	fwrite(&format, 2, 1, file);
	fwrite(&CHANNELS, 2, 1, file);
	fwrite(&RATE, 4, 1, file);
	fwrite(&byte_rate, 4, 1, file);
	fwrite(&block_align, 2, 1, file);
	fwrite(&bits, 2, 1, file);
	fwrite("data", 1, 4, file);
	fwrite(&data_bytes, 4, 1, file);

	for (DWORD i = 0; i < frames; ++i) {
		const double t = (double)i / RATE;
		const double envelope = std::sin(3.14159265 * t / seconds); /* 淡入淡出 */
		const int16_t sample =
			(int16_t)(32767.0 * amplitude * envelope * std::sin(2 * 3.14159265 * 440.0 * t));
		const int16_t frame[2] = {sample, sample};
		fwrite(frame, sizeof(frame), 1, file);
	}

	fclose(file);
	return true;
}

struct Child {
	PROCESS_INFORMATION info = {};
	bool ok = false;
};

Child spawn_player(const std::wstring &wav)
{
	std::wstring command = L"powershell.exe -NoProfile -WindowStyle Hidden -Command "
			       L"\"$p = New-Object Media.SoundPlayer '" +
			       wav +
			       L"'; $p.PlayLooping(); Start-Sleep -Seconds 4; $p.Stop()\"";

	STARTUPINFOW startup = {};
	startup.cb = sizeof(startup);
	Child child;
	child.ok = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
				  CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child.info);
	return child;
}

} // namespace

int main()
{
	/* ActivateAudioInterfaceAsync 走 COM：调用线程必须先初始化。
	 * 插件里由混音线程负责，这里由 main 负责。 */
	const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	if (FAILED(com)) {
		std::printf("CoInitializeEx failed: 0x%08lX\n", (unsigned long)com);
		return 2;
	}

	const std::wstring wav = temp_wav();
	if (!write_tone(wav, 4.0, 0.05)) {
		std::printf("cannot write %ls\n", wav.c_str());
		return 2;
	}

	Child child = spawn_player(wav);
	if (!child.ok) {
		std::printf("CreateProcess failed: %lu\n", (unsigned long)GetLastError());
		return 2;
	}
	CloseHandle(child.info.hThread);
	Sleep(700); /* 等 powershell 起来并开始播放 */

	ProcessAudioSession session;
	const bool started = session.start(child.info.dwProcessId, SPEAKERS_STEREO, RATE);
	std::printf("pid=%lu start=%s\n", (unsigned long)child.info.dwProcessId,
		    started ? "yes" : "no");

	std::vector<float> block(480 * CHANNELS, 0.0f);
	size_t frames = 0;
	float peak = 0.0f;
	bool saw_running = false;

	for (int i = 0; i < 400; ++i) { /* ~2 s */
		session.service();
		if (session.running())
			saw_running = true;

		const size_t got = session.read(block.data(), 480);
		frames += got;
		for (float v : block) {
			if (std::fabs(v) > peak)
				peak = std::fabs(v);
		}
		Sleep(5);
	}

	const uint64_t total = session.frames_total();
	std::printf("state=%s running=%s frames_read=%zu wasapi_frames=%llu peak=%.4f\n",
		    session.state_name(), saw_running ? "yes" : "no", frames,
		    (unsigned long long)total, (double)peak);

	TerminateProcess(child.info.hProcess, 0);
	CloseHandle(child.info.hProcess);
	DeleteFileW(wav.c_str());

	const bool pass = saw_running && frames > 0 && peak > 0.001f;
	std::printf("\nRESULT: %s\n", pass ? "PASS" : "FAIL");
	std::printf("（本测试会播放约 4 秒、振幅 0.05 的 440 Hz 正弦，音量很小）\n");
	return pass ? 0 : 1;
}
