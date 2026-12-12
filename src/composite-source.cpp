/*
obs-selective-fullscreen
Copyright (C) 2026 Julian <juliii@gmail.com>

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

#include <obs-module.h>
#include <plugin-support.h>
#include <util/platform.h>

#include "audio-mixer.h"
#include "wgc-capture.h"
#include "window-tracker.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

constexpr size_t MAX_CAPTURES = 32;
constexpr uint64_t CREATE_RETRY_MS = 5000;
constexpr float MONITOR_RECHECK_SECONDS = 1.0f;
/* Keep a capture alive this long after its window's title stops matching, so
 * transient title changes (browser tab switches) don't restart the session. */
constexpr uint64_t TITLE_LINGER_MS = 3000;

std::wstring utf8_to_wide(const char *utf8)
{
	std::wstring result;
	if (!utf8 || !*utf8)
		return result;
	wchar_t *wide = nullptr;
	os_utf8_to_wcs_ptr(utf8, 0, &wide);
	if (wide) {
		result = wide;
		bfree(wide);
	}
	return result;
}

std::string wide_to_utf8(const std::wstring &wide)
{
	std::string result;
	if (wide.empty())
		return result;
	char *utf8 = nullptr;
	os_wcs_to_utf8_ptr(wide.c_str(), 0, &utf8);
	if (utf8) {
		result = utf8;
		bfree(utf8);
	}
	return result;
}

struct SourceSettings {
	std::wstring monitor_id;
	std::vector<FilterRule> rules;
	bool match_full_path = false;
	bool allow_tool_windows = false;
	bool cursor = true;
	bool pause_when_hidden = true;
	/* Audio: capture the sound of the selected applications. Windows only
	 * exposes per-process loopback, so the unit here is an application, not
	 * a window. */
	bool capture_audio = false;
	int audio_mode = 0;                      /* 0 = all, 1 = only listed, 2 = all but listed */
	std::vector<std::wstring> audio_apps;    /* exe names / full paths, title filters stripped */
	/* Scaled-layout mode: report a smaller (canvas-sized) source and remap each
	 * window's desktop position proportionally while keeping its pixel size. */
	bool scaled_layout = false;
	bool shrink_oversized = true; /* shrink windows larger than the target, else clip them */
	int target_width = 0;         /* 0 = match the OBS base canvas */
	int target_height = 0;        /* 0 = match the OBS base canvas */
};

struct CompositeSource {
	obs_source_t *source = nullptr;

	std::mutex settings_mutex;
	SourceSettings settings;
	bool settings_changed = true;

	WindowTracker tracker;
	MonitorInfo monitor;
	bool monitor_valid = false;
	float monitor_check_elapsed = MONITOR_RECHECK_SECONDS;
	std::atomic<uint32_t> width{0};
	std::atomic<uint32_t> height{0};

	/* Written in tick, read in render (both on the OBS graphics thread, like
	 * monitor/draw_list). In scaled mode these hold the target canvas size and
	 * the render remaps into it; otherwise they equal the monitor size. */
	bool scaled_layout = false;
	bool shrink_oversized = true;
	uint32_t target_w = 0;
	uint32_t target_h = 0;

	/* Flipped from show/hide callbacks (any thread); read in tick. */
	std::atomic<bool> showing{false};

	std::map<HWND, std::unique_ptr<WgcWindowCapture>> captures;
	std::map<HWND, uint64_t> failed_windows;     /* hwnd -> earliest retry (ms) */
	std::map<HWND, uint64_t> title_last_matched; /* hwnd -> last title match (ms) */
	std::vector<TrackedWindow> draw_list;        /* bottom-to-top */

	std::unique_ptr<AudioMixer> audio;
	bool audio_apps_warned = false;
};

/* 把「应用列表 + 音频范围」折算成混音器的筛选条件。
 *
 *   全部选中应用   → include = 画面的应用集合
 *   仅下列应用     → include = 音频列表
 *   除下列应用     → include = 画面的应用集合, exclude = 音频列表
 *
 * 注意音频的单位是**可执行文件**：同一进程的所有窗口共用一条音频流，
 * 所以这里只取 FilterRule 的 exe 部分，标题过滤在音频侧无效。 */
AudioFilter build_audio_filter(const SourceSettings &settings)
{
	AudioFilter filter;
	filter.match_full_path = settings.match_full_path;

	std::vector<std::wstring> video_apps;
	video_apps.reserve(settings.rules.size());
	for (const FilterRule &rule : settings.rules)
		video_apps.push_back(rule.exe);

	if (settings.audio_mode == 1) {
		filter.include = settings.audio_apps;
	} else {
		filter.include = video_apps;
		if (settings.audio_mode == 2)
			filter.exclude = settings.audio_apps;
	}
	return filter;
}

void pcc_update(void *data, obs_data_t *settings)
{
	auto *s = static_cast<CompositeSource *>(data);

	SourceSettings parsed;
	parsed.monitor_id = utf8_to_wide(obs_data_get_string(settings, "monitor"));
	parsed.match_full_path = obs_data_get_bool(settings, "match_full_path");
	parsed.allow_tool_windows = obs_data_get_bool(settings, "allow_tool_windows");
	parsed.cursor = obs_data_get_bool(settings, "cursor");
	parsed.pause_when_hidden = obs_data_get_bool(settings, "pause_when_hidden");
	parsed.scaled_layout = obs_data_get_bool(settings, "scaled_layout");
	parsed.shrink_oversized = obs_data_get_bool(settings, "shrink_oversized");
	parsed.target_width = (int)obs_data_get_int(settings, "target_width");
	parsed.target_height = (int)obs_data_get_int(settings, "target_height");

	obs_data_array_t *list = obs_data_get_array(settings, "process_list");
	if (list) {
		const size_t count = obs_data_array_count(list);
		for (size_t i = 0; i < count; i++) {
			obs_data_t *item = obs_data_array_item(list, i);
			std::wstring value = utf8_to_wide(obs_data_get_string(item, "value"));
			obs_data_release(item);

			/* Optional "exe|title-substring" syntax; '|' is illegal in
			 * Windows paths, so splitting on the first one is safe. */
			const auto trim = [](std::wstring text) {
				const size_t begin = text.find_first_not_of(L" \t");
				const size_t end = text.find_last_not_of(L" \t");
				return begin == std::wstring::npos ? std::wstring()
								   : text.substr(begin, end - begin + 1);
			};

			FilterRule rule;
			const size_t separator = value.find(L'|');
			if (separator == std::wstring::npos) {
				rule.exe = std::move(value);
			} else {
				rule.exe = trim(value.substr(0, separator));
				rule.title = trim(value.substr(separator + 1));
			}
			if (!rule.exe.empty())
				parsed.rules.push_back(std::move(rule));
		}
		obs_data_array_release(list);
	}

	/* ---- 音频 ---- */
	parsed.capture_audio = obs_data_get_bool(settings, "capture_audio");
	parsed.audio_mode = std::clamp((int)obs_data_get_int(settings, "audio_mode"), 0, 2);

	obs_data_array_t *audio_list = obs_data_get_array(settings, "audio_list");
	if (audio_list) {
		const size_t count = obs_data_array_count(audio_list);
		for (size_t i = 0; i < count; i++) {
			obs_data_t *item = obs_data_array_item(audio_list, i);
			std::wstring value = utf8_to_wide(obs_data_get_string(item, "value"));
			obs_data_release(item);

			/* 音频粒度是进程，`|标题` 过滤在这里没有意义：同一个进程的
			 * 所有窗口共用一条音频流。剥掉并在日志里说一次。 */
			const size_t separator = value.find(L'|');
			if (separator != std::wstring::npos) {
				value.resize(separator);
				if (!s->audio_apps_warned) {
					s->audio_apps_warned = true;
					obs_log(LOG_INFO,
						"audio: title filters are ignored (audio is per process)");
				}
			}

			const size_t begin = value.find_first_not_of(L" \t");
			const size_t end = value.find_last_not_of(L" \t");
			if (begin != std::wstring::npos)
				parsed.audio_apps.push_back(value.substr(begin, end - begin + 1));
		}
		obs_data_array_release(audio_list);
	}

	std::lock_guard<std::mutex> lock(s->settings_mutex);
	const bool tool_windows_changed =
		s->settings.allow_tool_windows != parsed.allow_tool_windows;
	s->settings = std::move(parsed);
	s->settings_changed = true;

	if (tool_windows_changed)
		obs_log(LOG_INFO, "include tool windows: %s",
			s->settings.allow_tool_windows ? "on" : "off");
}

void pcc_tick(void *data, float seconds)
{
	auto *s = static_cast<CompositeSource *>(data);

	SourceSettings settings;
	bool changed;
	{
		std::lock_guard<std::mutex> lock(s->settings_mutex);
		settings = s->settings;
		changed = s->settings_changed;
		s->settings_changed = false;
	}

	if (changed) {
		s->tracker.set_filter(settings.rules, settings.match_full_path);
		s->tracker.set_allow_tool_windows(settings.allow_tool_windows);
		for (auto &entry : s->captures)
			entry.second->set_cursor_enabled(settings.cursor);

		if (s->audio) {
			s->audio->set_filter(build_audio_filter(settings));
			s->audio->set_enabled(settings.capture_audio);
		}
	}

	s->monitor_check_elapsed += seconds;
	if (changed || s->monitor_check_elapsed >= MONITOR_RECHECK_SECONDS) {
		s->monitor_check_elapsed = 0.0f;
		s->monitor_valid = find_monitor_by_id(settings.monitor_id, s->monitor);

		s->scaled_layout = settings.scaled_layout;
		s->shrink_oversized = settings.shrink_oversized;

		if (s->monitor_valid) {
			const uint32_t mon_w = (uint32_t)(s->monitor.rect.right - s->monitor.rect.left);
			const uint32_t mon_h = (uint32_t)(s->monitor.rect.bottom - s->monitor.rect.top);

			/* In scaled mode the source is the target canvas size (manual
			 * override, else the OBS base canvas); otherwise it is the
			 * monitor size and the render maps 1:1. */
			uint32_t target_w = mon_w;
			uint32_t target_h = mon_h;
			if (settings.scaled_layout) {
				obs_video_info ovi;
				const bool have_ovi = obs_get_video_info(&ovi);
				target_w = settings.target_width > 0 ? (uint32_t)settings.target_width
								     : (have_ovi ? ovi.base_width : mon_w);
				target_h = settings.target_height > 0 ? (uint32_t)settings.target_height
								      : (have_ovi ? ovi.base_height : mon_h);
				if (target_w == 0)
					target_w = mon_w;
				if (target_h == 0)
					target_h = mon_h;
			}

			s->target_w = target_w;
			s->target_h = target_h;
			s->width = target_w;
			s->height = target_h;
		} else {
			s->target_w = 0;
			s->target_h = 0;
			s->width = 0;
			s->height = 0;
		}
	}

	const bool paused = settings.pause_when_hidden && !s->showing;
	/* 视频停下时音频也停：源都不在任何场景里了，没有理由继续占着设备。
	 * 注意这里与画面清空解耦——pause_when_hidden 关掉时视频照旧。 */
	if (s->audio)
		s->audio->set_paused(paused);

	if (!s->monitor_valid || settings.rules.empty() || paused) {
		s->draw_list.clear();
		s->captures.clear(); /* closes the WGC sessions */
		s->failed_windows.clear();
		s->title_last_matched.clear();
		return;
	}

	std::vector<TrackedWindow> windows = s->tracker.scan(s->monitor.rect);
	const uint64_t now = GetTickCount64();

	for (const TrackedWindow &window : windows) {
		if (window.title_matched)
			s->title_last_matched[window.hwnd] = now;
	}

	/* Drop captures for windows that vanished, whose item closed, or whose
	 * title stopped matching longer than the linger period ago. */
	for (auto it = s->captures.begin(); it != s->captures.end();) {
		const HWND hwnd = it->first;
		const auto tracked = std::find_if(windows.begin(), windows.end(),
						  [hwnd](const TrackedWindow &w) { return w.hwnd == hwnd; });
		bool keep = tracked != windows.end() && !it->second->closed();
		if (keep && !tracked->title_matched) {
			const auto matched = s->title_last_matched.find(hwnd);
			keep = matched != s->title_last_matched.end() && now - matched->second <= TITLE_LINGER_MS;
		}
		if (keep)
			++it;
		else
			it = s->captures.erase(it);
	}
	for (auto it = s->failed_windows.begin(); it != s->failed_windows.end();) {
		const HWND hwnd = it->first;
		const bool still_matched = std::any_of(windows.begin(), windows.end(),
						       [hwnd](const TrackedWindow &w) { return w.hwnd == hwnd; });
		if (!still_matched)
			it = s->failed_windows.erase(it);
		else
			++it;
	}
	for (auto it = s->title_last_matched.begin(); it != s->title_last_matched.end();) {
		const HWND hwnd = it->first;
		const bool still_tracked = std::any_of(windows.begin(), windows.end(),
						       [hwnd](const TrackedWindow &w) { return w.hwnd == hwnd; });
		if (!still_tracked)
			it = s->title_last_matched.erase(it);
		else
			++it;
	}

	/* Start captures for newly matched windows. */
	for (const TrackedWindow &window : windows) {
		if (s->captures.size() >= MAX_CAPTURES)
			break;
		if (!window.title_matched)
			continue;
		if (s->captures.count(window.hwnd))
			continue;

		auto failed = s->failed_windows.find(window.hwnd);
		if (failed != s->failed_windows.end()) {
			if (failed->second > now)
				continue;
			s->failed_windows.erase(failed);
		}

		auto capture = std::make_unique<WgcWindowCapture>(window.hwnd, settings.cursor);
		if (capture->valid()) {
			obs_log(LOG_INFO, "capture started for window %p", window.hwnd);
			s->captures.emplace(window.hwnd, std::move(capture));
		} else {
			obs_log(LOG_INFO, "Could not start WGC capture for window %p (elevated process?)", window.hwnd);
			s->failed_windows[window.hwnd] = now + CREATE_RETRY_MS;
		}
	}

	s->draw_list = std::move(windows);
}

void pcc_render(void *data, gs_effect_t *)
{
	auto *s = static_cast<CompositeSource *>(data);
	if (!s->monitor_valid)
		return;

	const RECT &mon = s->monitor.rect;
	const double desktop_w = (double)(mon.right - mon.left);
	const double desktop_h = (double)(mon.bottom - mon.top);
	/* Target space the windows are mapped into. Equals the desktop size when
	 * scaled mode is off, so the mapping below is an exact 1:1 identity. */
	const double target_w = s->target_w ? (double)s->target_w : desktop_w;
	const double target_h = s->target_h ? (double)s->target_h : desktop_h;
	const bool scaled = s->scaled_layout;
	const bool shrink = s->shrink_oversized;

	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_eparam_t *image = gs_effect_get_param_by_name(effect, "image");

	const bool previous_srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_blend_state_push();
	/* WGC frames carry premultiplied alpha (rounded corners etc.). */
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);

	for (const TrackedWindow &window : s->draw_list) {
		if (!window.drawable || !window.title_matched)
			continue;

		auto it = s->captures.find(window.hwnd);
		if (it == s->captures.end())
			continue;
		gs_texture_t *texture = it->second->texture();
		if (!texture)
			continue;

		const RECT &wr = window.window_rect;
		const RECT &vr = window.visible_rect;

		/* Crop the invisible resize borders that GetWindowRect (and the
		 * WGC frame) include but DWM's visible frame does not. */
		const long crop_x = std::max(0L, vr.left - wr.left);
		const long crop_y = std::max(0L, vr.top - wr.top);
		const double win_w = (double)(vr.right - vr.left);
		const double win_h = (double)(vr.bottom - vr.top);
		const double win_x = (double)(vr.left - mon.left);
		const double win_y = (double)(vr.top - mon.top);

		/* Pixel scale applied to this window and its top-left position in
		 * target space. Default mode is the identity (scale 1, target ==
		 * desktop) so dst == win position, matching the original 1:1 path. */
		double scale = 1.0;
		double dst_x = win_x;
		double dst_y = win_y;
		if (scaled) {
			/* In shrink mode, windows larger than the target shrink
			 * (aspect-preserved) just enough to fit; in clip mode they
			 * keep native size and overflow is cut by the edge clipping. */
			if (shrink) {
				if (win_w > target_w)
					scale = std::min(scale, target_w / win_w);
				if (win_h > target_h)
					scale = std::min(scale, target_h / win_h);
			}
			const double drawn_w = win_w * scale;
			const double drawn_h = win_h * scale;
			/* Map the window's desktop travel range onto the target's, so
			 * a window at a desktop edge lands at the matching target edge
			 * while keeping its (possibly shrunk) pixel size. */
			dst_x = desktop_w > win_w ? win_x * (target_w - drawn_w) / (desktop_w - win_w)
						  : (target_w - drawn_w) * 0.5;
			dst_y = desktop_h > win_h ? win_y * (target_h - drawn_h) / (desktop_h - win_h)
						  : (target_h - drawn_h) * 0.5;
		}
		const double drawn_w = win_w * scale;
		const double drawn_h = win_h * scale;

		/* Clip to the target canvas (in target space). */
		const double clip_left = std::max(0.0, -dst_x);
		const double clip_top = std::max(0.0, -dst_y);
		const double clip_right = std::max(0.0, dst_x + drawn_w - target_w);
		const double clip_bottom = std::max(0.0, dst_y + drawn_h - target_h);

		/* Convert the clipped extents back into texture (source) pixels. */
		const double inv_scale = 1.0 / scale;
		double sub_x = (double)crop_x + clip_left * inv_scale;
		double sub_y = (double)crop_y + clip_top * inv_scale;
		double sub_width = win_w - (clip_left + clip_right) * inv_scale;
		double sub_height = win_h - (clip_top + clip_bottom) * inv_scale;

		/* The texture may lag one frame behind the window rect during
		 * live resizes; clamp so we never sample outside it. */
		const double texture_width = (double)gs_texture_get_width(texture);
		const double texture_height = (double)gs_texture_get_height(texture);
		if (sub_x >= texture_width || sub_y >= texture_height)
			continue;
		sub_width = std::min(sub_width, texture_width - sub_x);
		sub_height = std::min(sub_height, texture_height - sub_y);
		if (sub_width <= 0.0 || sub_height <= 0.0)
			continue;

		gs_effect_set_texture_srgb(image, texture);
		while (gs_effect_loop(effect, "Draw")) {
			gs_matrix_push();
			gs_matrix_translate3f((float)(dst_x + clip_left), (float)(dst_y + clip_top), 0.0f);
			if (scale != 1.0)
				gs_matrix_scale3f((float)scale, (float)scale, 1.0f);
			gs_draw_sprite_subregion(texture, 0, (uint32_t)llround(sub_x), (uint32_t)llround(sub_y),
						 (uint32_t)llround(sub_width), (uint32_t)llround(sub_height));
			gs_matrix_pop();
		}
	}

	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous_srgb);
}

const char *pcc_get_name(void *)
{
	return obs_module_text("SourceName");
}

void *pcc_create(obs_data_t *settings, obs_source_t *source)
{
	auto *s = new CompositeSource;
	s->source = source;
	/* 先建混音器再读设置：混音线程初始是禁用状态，等 tick 把设置灌进去 */
	s->audio = std::make_unique<AudioMixer>(source);
	pcc_update(s, settings);
	return s;
}

void pcc_destroy(void *data)
{
	auto *s = static_cast<CompositeSource *>(data);
	/* 先停音频线程再释放，确保没有线程还在写这个源 */
	if (s->audio) {
		s->audio->shutdown();
		s->audio.reset();
	}
	delete s;
}

/* show/hide may fire from the UI thread; captures are only touched in tick,
 * so these just flip the flag. */
void pcc_show(void *data)
{
	static_cast<CompositeSource *>(data)->showing = true;
}

void pcc_hide(void *data)
{
	static_cast<CompositeSource *>(data)->showing = false;
}

uint32_t pcc_get_width(void *data)
{
	return static_cast<CompositeSource *>(data)->width;
}

uint32_t pcc_get_height(void *data)
{
	return static_cast<CompositeSource *>(data)->height;
}

void pcc_get_defaults(obs_data_t *settings)
{
	obs_data_set_default_bool(settings, "cursor", true);
	obs_data_set_default_bool(settings, "match_full_path", false);
	obs_data_set_default_bool(settings, "allow_tool_windows", false);
	obs_data_set_default_bool(settings, "pause_when_hidden", true);
	obs_data_set_default_string(settings, "monitor", "");
	obs_data_set_default_bool(settings, "scaled_layout", false);
	obs_data_set_default_bool(settings, "shrink_oversized", true);
	obs_data_set_default_int(settings, "target_width", 0);
	obs_data_set_default_int(settings, "target_height", 0);
	obs_data_set_default_bool(settings, "capture_audio", false);
	obs_data_set_default_int(settings, "audio_mode", 0);
}

/* Fill an "add running application" dropdown with every process that owns a
 * visible top-level window. Shared by the video list and the audio list. */
void populate_running_apps(obs_property_t *property, bool allow_tool_windows)
{
	if (!property)
		return;

	obs_property_list_clear(property);
	obs_property_list_add_string(property, obs_module_text("AddProcess.None"), "");

	for (const std::wstring &exe : enumerate_window_executables(allow_tool_windows)) {
		const std::string name = wide_to_utf8(exe);
		obs_property_list_add_string(property, name.c_str(), name.c_str());
	}
}

/* Append the value picked in `pick_key` to the editable list `list_key`,
 * skipping duplicates, then reset the dropdown. */
bool append_picked_app(obs_data_t *settings, const char *list_key, const char *pick_key)
{
	const char *value = obs_data_get_string(settings, pick_key);
	if (!value || !*value)
		return false;

	obs_data_array_t *list = obs_data_get_array(settings, list_key);
	if (!list)
		list = obs_data_array_create();

	bool duplicate = false;
	const size_t count = obs_data_array_count(list);
	for (size_t i = 0; i < count; i++) {
		obs_data_t *item = obs_data_array_item(list, i);
		if (_stricmp(obs_data_get_string(item, "value"), value) == 0)
			duplicate = true;
		obs_data_release(item);
	}

	if (!duplicate) {
		obs_data_t *item = obs_data_create();
		obs_data_set_string(item, "value", value);
		obs_data_array_push_back(list, item);
		obs_data_release(item);
	}

	obs_data_set_array(settings, list_key, list);
	obs_data_array_release(list);
	obs_data_set_string(settings, pick_key, "");
	return true;
}

bool add_process_modified(obs_properties_t *, obs_property_t *, obs_data_t *settings)
{
	return append_picked_app(settings, "process_list", "add_process");
}

bool audio_add_process_modified(obs_properties_t *, obs_property_t *, obs_data_t *settings)
{
	return append_picked_app(settings, "audio_list", "audio_add_process");
}

/* Re-populate the "add running application" lists when the tool-window switch
 * flips, so processes that only own a tool window (e.g. an in-game web view
 * hosted by a helper process) become selectable without reopening properties. */
bool allow_tool_windows_modified(obs_properties_t *props, obs_property_t *, obs_data_t *settings)
{
	const bool allow_tool = obs_data_get_bool(settings, "allow_tool_windows");
	populate_running_apps(obs_properties_get(props, "add_process"), allow_tool);
	populate_running_apps(obs_properties_get(props, "audio_add_process"), allow_tool);
	return true;
}

/* Audio options are only relevant once audio capture is on; the application
 * list inside them is only relevant when the range is not "all". */
bool audio_modified(obs_properties_t *props, obs_property_t *, obs_data_t *settings)
{
	const bool on = obs_data_get_bool(settings, "capture_audio");
	const bool listed = on && obs_data_get_int(settings, "audio_mode") != 0;

	obs_property_set_visible(obs_properties_get(props, "audio_mode"), on);
	obs_property_set_visible(obs_properties_get(props, "audio_list"), listed);
	obs_property_set_visible(obs_properties_get(props, "audio_add_process"), listed);
	obs_property_set_visible(obs_properties_get(props, "audio_add_all"), listed);
	return true;
}

/* One click to mirror the video application list into the audio list, so
 * users do not have to retype names; they then delete the rows they want
 * silent. Title filters are stripped — audio is matched per process. */
bool audio_add_all_clicked(obs_properties_t *, obs_property_t *, void *data)
{
	auto *s = static_cast<CompositeSource *>(data);
	if (!s)
		return false;

	obs_data_t *settings = obs_source_get_settings(s->source);
	obs_data_array_t *video = obs_data_get_array(settings, "process_list");
	obs_data_array_t *audio = obs_data_array_create();

	if (video) {
		const size_t count = obs_data_array_count(video);
		for (size_t i = 0; i < count; i++) {
			obs_data_t *item = obs_data_array_item(video, i);
			std::string value = obs_data_get_string(item, "value");
			obs_data_release(item);

			const size_t separator = value.find('|');
			if (separator != std::string::npos)
				value.resize(separator);

			const size_t begin = value.find_first_not_of(" \t");
			const size_t end = value.find_last_not_of(" \t");
			if (begin == std::string::npos)
				continue;
			value = value.substr(begin, end - begin + 1);
			if (value.empty())
				continue;

			obs_data_t *entry = obs_data_create();
			obs_data_set_string(entry, "value", value.c_str());
			obs_data_array_push_back(audio, entry);
			obs_data_release(entry);
		}
		obs_data_array_release(video);
	}

	obs_data_set_array(settings, "audio_list", audio);
	obs_data_array_release(audio);
	obs_data_release(settings);
	return true;
}

/* Show the scaled-layout sub-options only while the mode is enabled. */
bool scaled_layout_modified(obs_properties_t *props, obs_property_t *, obs_data_t *settings)
{
	const bool scaled = obs_data_get_bool(settings, "scaled_layout");
	obs_property_set_visible(obs_properties_get(props, "shrink_oversized"), scaled);
	obs_property_set_visible(obs_properties_get(props, "target_width"), scaled);
	obs_property_set_visible(obs_properties_get(props, "target_height"), scaled);
	return true;
}

obs_properties_t *pcc_get_properties(void *data)
{
	obs_properties_t *props = obs_properties_create();

	obs_property_t *monitor_list = obs_properties_add_list(props, "monitor", obs_module_text("Monitor"),
							       OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	for (const MonitorInfo &monitor : enumerate_monitors()) {
		const std::string name = wide_to_utf8(monitor.name);
		const std::string id = wide_to_utf8(monitor.id);
		obs_property_list_add_string(monitor_list, name.c_str(), id.c_str());
	}

	obs_property_t *process_list =
		obs_properties_add_editable_list(props, "process_list", obs_module_text("ProcessList"),
						 OBS_EDITABLE_LIST_TYPE_STRINGS, nullptr, nullptr);
	obs_property_set_long_description(process_list, obs_module_text("ProcessList.Tooltip"));

	obs_property_t *add_process = obs_properties_add_list(props, "add_process", obs_module_text("AddProcess"),
							      OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);

	bool allow_tool_windows = false;
	if (data) {
		auto *s = static_cast<CompositeSource *>(data);
		obs_data_t *settings = obs_source_get_settings(s->source);
		allow_tool_windows = obs_data_get_bool(settings, "allow_tool_windows");
		obs_data_release(settings);
	}
	populate_running_apps(add_process, allow_tool_windows);
	obs_property_set_modified_callback(add_process, add_process_modified);

	obs_property_t *tool_windows =
		obs_properties_add_bool(props, "allow_tool_windows", obs_module_text("AllowToolWindows"));
	obs_property_set_long_description(tool_windows, obs_module_text("AllowToolWindows.Tooltip"));
	obs_property_set_modified_callback(tool_windows, allow_tool_windows_modified);

	obs_properties_add_bool(props, "match_full_path", obs_module_text("MatchFullPath"));
	obs_properties_add_bool(props, "cursor", obs_module_text("CaptureCursor"));
	obs_properties_add_bool(props, "pause_when_hidden", obs_module_text("PauseWhenHidden"));

	obs_property_t *scaled = obs_properties_add_bool(props, "scaled_layout", obs_module_text("ScaledLayout"));
	obs_property_set_long_description(scaled, obs_module_text("ScaledLayout.Tooltip"));
	obs_property_set_modified_callback(scaled, scaled_layout_modified);

	obs_properties_add_bool(props, "shrink_oversized", obs_module_text("ShrinkOversized"));
	obs_property_t *target_w =
		obs_properties_add_int(props, "target_width", obs_module_text("TargetWidth"), 0, 16384, 1);
	obs_property_t *target_h =
		obs_properties_add_int(props, "target_height", obs_module_text("TargetHeight"), 0, 16384, 1);
	obs_property_int_set_suffix(target_w, " px");
	obs_property_int_set_suffix(target_h, " px");
	obs_property_set_long_description(target_w, obs_module_text("TargetSize.Tooltip"));
	obs_property_set_long_description(target_h, obs_module_text("TargetSize.Tooltip"));

	/* Match the sub-options' initial visibility to the saved setting. */
	obs_property_set_visible(obs_properties_get(props, "shrink_oversized"), false);
	obs_property_set_visible(obs_properties_get(props, "target_width"), false);
	obs_property_set_visible(obs_properties_get(props, "target_height"), false);
	if (data) {
		auto *s = static_cast<CompositeSource *>(data);
		obs_data_t *settings = obs_source_get_settings(s->source);
		scaled_layout_modified(props, scaled, settings);
		obs_data_release(settings);
	}

	/* ---- 音频 ---- */
	obs_property_t *audio_on =
		obs_properties_add_bool(props, "capture_audio", obs_module_text("Audio.Capture"));
	obs_property_set_long_description(audio_on, obs_module_text("Audio.Capture.Tooltip"));
	obs_property_set_modified_callback(audio_on, audio_modified);

	obs_property_t *audio_mode =
		obs_properties_add_list(props, "audio_mode", obs_module_text("Audio.Range"),
					OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(audio_mode, obs_module_text("Audio.Range.All"), 0);
	obs_property_list_add_int(audio_mode, obs_module_text("Audio.Range.Only"), 1);
	obs_property_list_add_int(audio_mode, obs_module_text("Audio.Range.Except"), 2);
	obs_property_set_modified_callback(audio_mode, audio_modified);

	obs_property_t *audio_list =
		obs_properties_add_editable_list(props, "audio_list", obs_module_text("Audio.Apps"),
						 OBS_EDITABLE_LIST_TYPE_STRINGS, nullptr, nullptr);
	obs_property_set_long_description(audio_list, obs_module_text("Audio.Apps.Tooltip"));

	obs_property_t *audio_add_process =
		obs_properties_add_list(props, "audio_add_process", obs_module_text("Audio.AddProcess"),
					OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	populate_running_apps(audio_add_process, allow_tool_windows);
	obs_property_set_modified_callback(audio_add_process, audio_add_process_modified);

	obs_property_t *audio_add = obs_properties_add_button2(
		props, "audio_add_all", obs_module_text("Audio.AddAll"), audio_add_all_clicked, data);
	obs_property_set_long_description(audio_add, obs_module_text("Audio.AddAll.Tooltip"));

	obs_property_set_visible(obs_properties_get(props, "audio_mode"), false);
	obs_property_set_visible(obs_properties_get(props, "audio_list"), false);
	obs_property_set_visible(obs_properties_get(props, "audio_add_process"), false);
	obs_property_set_visible(obs_properties_get(props, "audio_add_all"), false);
	if (data) {
		auto *s = static_cast<CompositeSource *>(data);
		obs_data_t *settings = obs_source_get_settings(s->source);
		audio_modified(props, audio_on, settings);
		obs_data_release(settings);
	}

	return props;
}

} // namespace

void register_composite_source()
{
	obs_source_info info = {};
	info.id = "selective_fullscreen_plus";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_CUSTOM_DRAW |
			    OBS_SOURCE_DO_NOT_DUPLICATE | OBS_SOURCE_SRGB;
	info.get_name = pcc_get_name;
	info.create = pcc_create;
	info.destroy = pcc_destroy;
	info.update = pcc_update;
	info.get_defaults = pcc_get_defaults;
	info.get_properties = pcc_get_properties;
	info.video_tick = pcc_tick;
	info.video_render = pcc_render;
	info.show = pcc_show;
	info.hide = pcc_hide;
	info.get_width = pcc_get_width;
	info.get_height = pcc_get_height;
	info.icon_type = OBS_ICON_TYPE_DESKTOP_CAPTURE;
	obs_register_source(&info);
}
