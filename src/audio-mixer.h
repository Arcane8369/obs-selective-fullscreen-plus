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

一个源对应多个应用，所以音频不能像单窗口采集那样「每会话自己写源」：
N 条流各写一个 obs_source_output_audio，帧序与时间戳会交错，听感就是爆音。
这里的做法是每会话一个环形缓冲，由**一条**线程按 10 ms 节拍取帧求和，
再把合成结果作为一个音频流输出。
*/

#pragma once

#include "audio-targets.h"

#include <obs.h>

#include <windows.h>

#include <memory>
#include <mutex>
#include <string>
#include <vector>

class AudioMixer {
public:
	/* owner 只在 shutdown() 之前被引用，调用方需保证销毁顺序 */
	explicit AudioMixer(obs_source_t *owner);
	~AudioMixer();

	AudioMixer(const AudioMixer &) = delete;
	AudioMixer &operator=(const AudioMixer &) = delete;

	void set_filter(const AudioFilter &filter);
	/* 采集音频总开关（属性面板那个勾） */
	void set_enabled(bool enabled);
	/* 源隐藏 + 暂停策略：停会话，避免后台白烧 CPU */
	void set_paused(bool paused);
	/* 停线程并关闭全部会话；可重复调用 */
	void shutdown();

	/* 当前会话数与是否在跑，属性面板/日志用 */
	int session_count() const;
	bool active() const;

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};
