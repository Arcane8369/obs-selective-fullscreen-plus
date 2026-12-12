/*
obs-selective-fullscreen-plus —— 多应用音频混音器
Copyright (C) 2026 Arcane

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

#include "audio-mixer.h"

#include "process-audio.h"

#include <plugin-support.h>
#include <util/platform.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <set>
#include <thread>

namespace {

/* 一个合成器通常选 1~3 个应用；8 个会话既能覆盖多开浏览器，又不会让
 * 单线程混音的负载失控。 */
constexpr size_t MAX_SESSIONS = 8;

/* 进程快照的间隔。太频繁会白烧 CPU，太慢则新启动的游戏要等一会儿才有声。 */
constexpr uint64_t SNAPSHOT_INTERVAL_NS = 2000000000ULL; /* 2 s */

/* 混音节拍：10 ms。挂 video_tick（60 fps）会变成 750 帧一块，太粗。 */
constexpr uint64_t BLOCK_NS = 10000000ULL;

constexpr float SIGNAL_THRESHOLD = 0.0005f;

std::string to_utf8(const std::wstring &wide)
{
	std::string out;
	if (wide.empty())
		return out;
	char *utf8 = nullptr;
	os_wcs_to_utf8_ptr(wide.c_str(), 0, &utf8);
	if (utf8) {
		out = utf8;
		bfree(utf8);
	}
	return out;
}

} // namespace

struct AudioMixer::Impl {
	obs_source_t *owner = nullptr;
	std::thread thread;
	HANDLE stop_event = nullptr;
	std::atomic<bool> alive{true};
	std::atomic<int> session_count{0};

	std::mutex mutex;
	AudioFilter filter;
	bool enabled = false;
	bool paused = false;
	bool dirty = true;

	/* 以下只在音频线程里访问 */
	std::vector<std::unique_ptr<ProcessAudioSession>> sessions;
	std::vector<float> mix;
	std::vector<float> scratch;
	enum speaker_layout speakers = SPEAKERS_STEREO;
	WORD channels = 2;
	DWORD rate = 48000;
	size_t block_frames = 480;
	uint64_t next_out_ns = 0;
	uint64_t last_snapshot_ns = 0;
	uint64_t last_stat_ns = 0;
	std::set<DWORD> announced;
	size_t announced_silence_logged = 0;
	size_t running_sessions = 0;
	size_t starved_sessions = 0;

	WORD channel_count(enum speaker_layout layout) const
	{
		switch (layout) {
		case SPEAKERS_MONO:
			return 1;
		case SPEAKERS_2POINT1:
			return 3;
		case SPEAKERS_4POINT0:
			return 4;
		case SPEAKERS_4POINT1:
			return 5;
		case SPEAKERS_5POINT1:
			return 6;
		case SPEAKERS_7POINT1:
			return 8;
		default:
			return 2;
		}
	}

	void configure_output()
	{
		struct obs_audio_info info = {};
		obs_get_audio_info(&info);
		speakers = info.speakers;
		rate = info.samples_per_sec ? info.samples_per_sec : 48000;
		channels = channel_count(speakers);
		block_frames = std::max<size_t>(1, rate / 100);
		mix.assign(block_frames * channels, 0.0f);
		scratch.assign(block_frames * channels, 0.0f);
		next_out_ns = 0;
	}

	void close_sessions()
	{
		for (auto &session : sessions) {
			if (session->running())
				obs_log(LOG_INFO, "audio: - pid=%lu (%s)", (unsigned long)session->pid(),
					to_utf8(session->exe()).c_str());
		}
		sessions.clear();
		announced.clear();
		session_count.store(0);
	}

	void refresh(const AudioFilter &wanted)
	{
		const std::vector<AudioTarget> targets = resolve_audio_targets(wanted);

		std::set<DWORD> wanted_pids;
		for (const AudioTarget &target : targets)
			wanted_pids.insert(target.pid);

		/* 先踢掉不再需要的会话：应用从列表移除、进程退出、超出上限 */
		sessions.erase(std::remove_if(sessions.begin(), sessions.end(),
					      [&](const std::unique_ptr<ProcessAudioSession> &session) {
						      if (wanted_pids.count(session->pid()))
							      return false;
						      obs_log(LOG_INFO,
							      "audio: - pid=%lu (%s) no longer selected",
							      (unsigned long)session->pid(),
							      to_utf8(session->exe()).c_str());
						      announced.erase(session->pid());
						      return true;
					      }),
		       sessions.end());

		bool capped = false;
		for (const AudioTarget &target : targets) {
			bool exists = false;
			for (const auto &session : sessions)
				exists = exists || session->pid() == target.pid;
			if (exists)
				continue;

			if (sessions.size() >= MAX_SESSIONS) {
				capped = true;
				continue;
			}

			auto session = std::make_unique<ProcessAudioSession>();
			session->set_exe(target.exe);
			if (session->start(target.pid, speakers, rate)) {
				obs_log(LOG_INFO, "audio: + pid=%lu (%s)", (unsigned long)target.pid,
					to_utf8(target.exe).c_str());
				sessions.push_back(std::move(session));
			} else {
				obs_log(LOG_WARNING, "audio: cannot open pid=%lu (%s)",
					(unsigned long)target.pid, to_utf8(target.exe).c_str());
			}
		}

		if (capped && announced_silence_logged < 1) {
			announced_silence_logged = 1;
			obs_log(LOG_WARNING, "audio: more than %u applications match, extra ones ignored",
				(unsigned)MAX_SESSIONS);
		}

		session_count.store((int)sessions.size());
	}

	void output_block(uint64_t timestamp)
	{
		std::fill(mix.begin(), mix.end(), 0.0f);

		size_t running_now = 0;
		size_t starved = 0;
		for (auto &session : sessions) {
			if (!session->running())
				continue;
			++running_now;

			const size_t got = session->read(scratch.data(), block_frames);
			if (got < block_frames)
				++starved;
			for (size_t i = 0; i < mix.size(); ++i)
				mix[i] += scratch[i];

			const float peak = session->peak();
			if (peak > SIGNAL_THRESHOLD && !announced.count(session->pid())) {
				announced.insert(session->pid());
				obs_log(LOG_INFO, "audio: pid=%lu (%s) first signal, peak=%.3f",
					(unsigned long)session->pid(),
					to_utf8(session->exe()).c_str(), (double)peak);
			}
		}

		running_sessions = running_now;
		starved_sessions = starved;

		/* 即使所有会话都没数据也要输出静音块：保持时钟连续。
		 * 断流会让 OBS 自己插静音，反而造成音画错位。 */
		struct obs_source_audio frame = {};
		frame.data[0] = reinterpret_cast<const uint8_t *>(mix.data());
		frame.frames = (uint32_t)block_frames;
		frame.speakers = speakers;
		frame.format = AUDIO_FORMAT_FLOAT;
		frame.samples_per_sec = (uint32_t)rate;
		frame.timestamp = timestamp;
		obs_source_output_audio(owner, &frame);
	}

	void run()
	{
		const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

		configure_output();
		last_snapshot_ns = 0;

		while (alive.load()) {
			bool want_enabled = false;
			bool want_paused = false;
			bool changed = false;
			AudioFilter wanted;
			{
				std::lock_guard<std::mutex> lock(mutex);
				want_enabled = enabled;
				want_paused = paused;
				changed = dirty;
				wanted = filter;
				dirty = false;
			}

			if (!want_enabled || want_paused) {
				if (!sessions.empty()) {
					close_sessions();
					next_out_ns = 0;
				}
				WaitForSingleObject(stop_event, 10);
				continue;
			}

			const uint64_t now = os_gettime_ns();
			bool need_snapshot = changed || last_snapshot_ns == 0 ||
					     now - last_snapshot_ns >= SNAPSHOT_INTERVAL_NS;

			/* OBS 的采样率/声道变了就重建，别让老会话按旧格式喂数据 */
			struct obs_audio_info info = {};
			obs_get_audio_info(&info);
			if (info.samples_per_sec != rate || info.speakers != speakers) {
				obs_log(LOG_INFO, "audio: output format changed, rebuilding sessions");
				close_sessions();
				configure_output();
				need_snapshot = true;
			}

			if (need_snapshot) {
				refresh(wanted);
				last_snapshot_ns = now;
			}

			for (auto &session : sessions)
				session->service();

			if (!next_out_ns)
				next_out_ns = now;
			if (now >= next_out_ns) {
				output_block(next_out_ns);
				next_out_ns += BLOCK_NS;
				/* 睡过头（系统卡顿）就重新对齐，不要一次性灌一大坨补回来 */
				if (now > next_out_ns + 5 * BLOCK_NS)
					next_out_ns = now;

				if (!last_stat_ns)
					last_stat_ns = now;
				if (now - last_stat_ns >= 10000000000ULL) {
					last_stat_ns = now;
					float peak = 0.0f;
					size_t total = 0;
					for (const auto &session : sessions) {
						peak = std::max(peak, session->peak());
						total += session->buffered_frames();
					}
					obs_log(LOG_INFO,
						"audio: %d session(s), %u up, %u starving, peak=%.4f, buffered=%u",
						(int)sessions.size(), (unsigned)running_sessions,
						(unsigned)starved_sessions, (double)peak, (unsigned)total);
				}
			}

			WaitForSingleObject(stop_event, 5);
		}

		close_sessions();
		if (SUCCEEDED(com))
			CoUninitialize();
	}

	void stop_thread()
	{
		if (!thread.joinable())
			return;
		alive.store(false);
		if (stop_event)
			SetEvent(stop_event);
		thread.join();
	}
};

AudioMixer::AudioMixer(obs_source_t *owner) : impl_(new Impl)
{
	impl_->owner = owner;
	impl_->stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	if (!impl_->stop_event) {
		obs_log(LOG_ERROR, "audio: cannot create stop event");
		return;
	}
	impl_->thread = std::thread([this]() { impl_->run(); });
}

AudioMixer::~AudioMixer()
{
	shutdown();
	if (impl_ && impl_->stop_event) {
		CloseHandle(impl_->stop_event);
		impl_->stop_event = nullptr;
	}
}

void AudioMixer::set_filter(const AudioFilter &filter)
{
	std::lock_guard<std::mutex> lock(impl_->mutex);
	if (impl_->filter != filter) {
		impl_->filter = filter;
		impl_->dirty = true;
	}
}

void AudioMixer::set_enabled(bool enabled)
{
	std::lock_guard<std::mutex> lock(impl_->mutex);
	if (impl_->enabled != enabled) {
		impl_->enabled = enabled;
		impl_->dirty = true;
		obs_log(LOG_INFO, "audio: capture %s", enabled ? "on" : "off");
	}
}

void AudioMixer::set_paused(bool paused)
{
	std::lock_guard<std::mutex> lock(impl_->mutex);
	if (impl_->paused != paused) {
		impl_->paused = paused;
		impl_->dirty = true;
	}
}

void AudioMixer::shutdown()
{
	if (!impl_)
		return;
	impl_->stop_thread();
}

int AudioMixer::session_count() const
{
	return impl_ ? impl_->session_count.load() : 0;
}

bool AudioMixer::active() const
{
	return impl_ && impl_->session_count.load() > 0;
}
