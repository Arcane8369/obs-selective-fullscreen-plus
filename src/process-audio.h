/*
obs-selective-fullscreen-plus —— 单路进程回环音频会话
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

移植自 advanced-window-capture 的 awc-audio.cpp（同为 GPL-2.0-or-later）。
区别在并发模型：那边是「一个会话一条线程、直接写 obs_source_output_audio」，
这边改成**拉取式**——会话没有自己的线程，由混音器的单线程调 service() 推进
状态机、调 read() 取样本。原因是一个源要对应多个应用，多线程各自写同一个源
会让帧序与时间戳交错，听感就是爆音。
*/

#pragma once

#include <obs.h>

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

/* WASAPI 进程回环（VAD\Process_Loopback，Windows 10 2004+）。
 *
 * 采集粒度是**进程**，取 INCLUDE_TARGET_PROCESS_TREE，即目标进程及其子进程。
 * 同一进程的多个窗口声音无法分离——这是系统的限制，不是实现取舍。
 */
class ProcessAudioSession {
public:
	ProcessAudioSession();
	~ProcessAudioSession();

	ProcessAudioSession(const ProcessAudioSession &) = delete;
	ProcessAudioSession &operator=(const ProcessAudioSession &) = delete;

	/* 发起激活。激活是异步的：返回 true 只代表请求已提交，
	 * 之后要靠 service() 轮询完成。speakers/rate 为目标输出格式。 */
	bool start(DWORD pid, enum speaker_layout speakers, DWORD rate);

	/* 推进状态机，必须在混音线程里周期调用（非阻塞）：
	 *   Activating → 轮询完成事件，就绪则 Initialize/Start → Running
	 *   Running    → 拉取新数据到内部缓冲；设备失效则转 Failed
	 *   Failed     → 到重试时间后重新激活 */
	void service();

	/* 取最多 frames 帧（交错 float32）。不足的部分补零，保证总是写满
	 * frames*channels 个样本——调用方不必再判断欠载。返回真实样本帧数。 */
	size_t read(float *dst, size_t frames);

	/* 丢弃最旧的 frames 帧（缓冲超上限时由会话自己在 push 里做，
	 * 这里导出是给自测用） */
	void discard(size_t frames);

	size_t buffered_frames() const;
	size_t capacity_frames() const;

	bool running() const;
	bool failed() const;
	/* 已经申请过会话（Activating / Running / Failed 之一） */
	bool active() const;

	float peak() const;
	void reset_peak();

	uint64_t frames_total() const;

	DWORD pid() const;
	void set_pid(DWORD pid);

	const std::wstring &exe() const;
	void set_exe(const std::wstring &exe);

	/* 会话内部状态的可读名字，写日志用 */
	const char *state_name() const;

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};
