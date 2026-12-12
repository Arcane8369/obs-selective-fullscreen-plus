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
*/

#include "audio-targets.h"

#include <tlhelp32.h>

#include <algorithm>
#include <cstddef>
#include <set>
#include <unordered_map>
#include <utility>

namespace {

std::wstring lower(std::wstring text)
{
	std::transform(text.begin(), text.end(), text.begin(),
		       [](wchar_t c) { return (wchar_t)towlower(c); });
	return text;
}

std::wstring base_name(const std::wstring &path)
{
	const size_t slash = path.find_last_of(L"\\/");
	return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

bool matches_any(const std::vector<std::wstring> &list, const std::wstring &path,
		 const std::wstring &base, bool match_full_path)
{
	for (const std::wstring &raw : list) {
		std::wstring rule = lower(raw);
		if (rule.empty())
			continue;
		for (wchar_t &c : rule) {
			if (c == L'/')
				c = L'\\';
		}
		const bool as_path = match_full_path || rule.find(L'\\') != std::wstring::npos;
		if (as_path ? (rule == path) : (rule == base))
			return true;
	}
	return false;
}

} // namespace

bool AudioFilter::operator==(const AudioFilter &other) const
{
	return match_full_path == other.match_full_path && include == other.include &&
	       exclude == other.exclude;
}

std::vector<AudioTarget> resolve_audio_targets(const AudioFilter &filter, bool reduce_roots)
{
	std::vector<AudioTarget> result;
	if (filter.include.empty())
		return result;

	std::vector<std::pair<DWORD, DWORD>> procs; /* pid, ppid */
	const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snapshot != INVALID_HANDLE_VALUE) {
		PROCESSENTRY32W entry = {};
		entry.dwSize = sizeof(entry);
		if (Process32FirstW(snapshot, &entry)) {
			do {
				procs.emplace_back(entry.th32ProcessID, entry.th32ParentProcessID);
			} while (Process32NextW(snapshot, &entry));
		}
		CloseHandle(snapshot);
	}

	std::unordered_map<DWORD, DWORD> parents;
	parents.reserve(procs.size());
	for (const auto &pair : procs)
		parents.emplace(pair.first, pair.second);

	std::vector<AudioTarget> hits;
	for (const auto &pair : procs) {
		const DWORD pid = pair.first;
		if (!pid || pid == 4)
			continue;

		std::wstring path;
		const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
		if (process) {
			wchar_t buffer[32768];
			DWORD size = (DWORD)std::size(buffer);
			if (QueryFullProcessImageNameW(process, 0, buffer, &size))
				path.assign(buffer, size);
			CloseHandle(process);
		}
		if (path.empty())
			continue; /* 系统/受保护进程，采不到 */

		const std::wstring lower_path = lower(path);
		const std::wstring base = base_name(lower_path);

		if (!matches_any(filter.include, lower_path, base, filter.match_full_path))
			continue;
		if (matches_any(filter.exclude, lower_path, base, filter.match_full_path))
			continue;

		hits.push_back({pid, base});
	}

	std::set<DWORD> hit_pids;
	for (const AudioTarget &target : hits)
		hit_pids.insert(target.pid);

	if (!reduce_roots) {
		std::sort(hits.begin(), hits.end(),
			  [](const AudioTarget &a, const AudioTarget &b) { return a.pid < b.pid; });
		return hits;
	}

	for (const AudioTarget &target : hits) {
		DWORD parent = parents.count(target.pid) ? parents[target.pid] : 0;
		bool covered = false;
		for (int guard = 0; parent && guard < 64; ++guard) {
			if (hit_pids.count(parent)) {
				covered = true;
				break;
			}
			const auto it = parents.find(parent);
			if (it == parents.end())
				break;
			parent = it->second;
		}
		if (!covered)
			result.push_back(target);
	}

	std::sort(result.begin(), result.end(),
		  [](const AudioTarget &a, const AudioTarget &b) { return a.pid < b.pid; });
	return result;
}
