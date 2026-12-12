/*
obs-selective-fullscreen-plus —— 「应用名 → 进程」解析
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

这一层刻意不依赖 OBS：只做规则匹配与进程树归约，方便用独立小工具验证。
*/

#pragma once

#include <windows.h>

#include <string>
#include <vector>

/* 哪些应用的声音要采。
 *
 * include 为空表示「一个都不采」——调用方总会显式填入画面应用集合，
 * 所以空集合只在应用列表本身就是空的时候出现。 */
struct AudioFilter {
	std::vector<std::wstring> include; /* 可执行文件名或全路径 */
	std::vector<std::wstring> exclude;
	bool match_full_path = false;

	bool operator==(const AudioFilter &other) const;
	bool operator!=(const AudioFilter &other) const { return !(*this == other); }
};

struct AudioTarget {
	DWORD pid = 0;
	std::wstring exe; /* 小写文件名，日志与去重用 */
};

/* 把应用名列表解析成实际要采的根进程：
 *
 *   Toolhelp 快照 → 逐个取 image path（受保护进程取不到就跳过）→ 规则匹配
 *   → 归约成根 PID（父链上已有命中 PID 的跳过，否则 INCLUDE_TREE 会重复采集）
 *
 * 结果按 pid 升序，便于日志比对。
 * reduce_roots=false 时返回未归约的全部命中，仅供自测对比用。 */
std::vector<AudioTarget> resolve_audio_targets(const AudioFilter &filter, bool reduce_roots = true);
