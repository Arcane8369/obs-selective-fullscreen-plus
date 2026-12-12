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
*/

#include "process-audio.h"

#include <obs.h>
#include <plugin-support.h>
#include <util/platform.h>

#include <windows.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <mmdeviceapi.h>
#include <propsys.h>

#include <wrl/client.h>
#include <wrl/implements.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

/* KSDATAFORMAT_SUBTYPE_IEEE_FLOAT = {00000003-0000-0010-8000-00AA00389B71}。
 * 手写 GUID，避免引入 ksmedia.h 带来的链接问题。 */
const GUID SUBTYPE_FLOAT = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

/* 与原生 wasapi 源一致：5 秒设备缓冲。注意 loopback 的实际延迟由引擎周期
 * 决定，不取决于这个值——这里取大只是换取更宽松的初始化成功率。 */
constexpr long long BUFFER_TIME_100NS = 5LL * 10000000LL;

/* 每会话缓冲上限 500 ms：吸收进程启动抖动，超了丢最旧而不是越积越多。 */
constexpr double FIFO_SECONDS = 0.5;

/* 失败后至少隔这么久再试，避免每轮快照都刷一次错误日志。 */
constexpr uint64_t RETRY_MS = 30000;

WORD channel_count(enum speaker_layout layout)
{
	switch (layout) {
	case SPEAKERS_MONO:
		return 1;
	case SPEAKERS_STEREO:
		return 2;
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

DWORD channel_mask(enum speaker_layout layout)
{
	switch (layout) {
	case SPEAKERS_MONO:
		return SPEAKER_FRONT_CENTER;
	case SPEAKERS_STEREO:
		return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
	case SPEAKERS_2POINT1:
		return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY;
	case SPEAKERS_4POINT0:
		return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
		       SPEAKER_BACK_CENTER;
	case SPEAKERS_4POINT1:
		return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
		       SPEAKER_LOW_FREQUENCY | SPEAKER_BACK_CENTER;
	case SPEAKERS_5POINT1:
		return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
		       SPEAKER_LOW_FREQUENCY | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
	case SPEAKERS_7POINT1:
		return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
		       SPEAKER_LOW_FREQUENCY | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT |
		       SPEAKER_SIDE_LEFT | SPEAKER_SIDE_RIGHT;
	default:
		return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
	}
}

bool process_alive(DWORD pid)
{
	HANDLE handle = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (!handle)
		return false;
	const DWORD rc = WaitForSingleObject(handle, 0);
	CloseHandle(handle);
	return rc == WAIT_TIMEOUT;
}

/* 激活完成回调：只负责把结果存下来并置事件，真正的初始化留在
 * service() 里做，这样混音线程永远不会阻塞在激活上。 */
class ActivationHandler
	: public Microsoft::WRL::RuntimeClass<
		  Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
		  Microsoft::WRL::FtmBase, IActivateAudioInterfaceCompletionHandler> {
public:
	ActivationHandler() { event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr); }

	~ActivationHandler()
	{
		if (event_)
			CloseHandle(event_);
		if (client_)
			client_->Release();
	}

	HANDLE event() const { return event_; }

	/* 只在 event 已置位后调用 */
	HRESULT take_client(IAudioClient **out)
	{
		*out = client_;
		client_ = nullptr;
		return result_;
	}

	HRESULT STDMETHODCALLTYPE
	ActivateCompleted(IActivateAudioInterfaceAsyncOperation *op) override
	{
		HRESULT hr_activate = E_FAIL;
		IUnknown *unknown = nullptr;

		const HRESULT hr_op = op->GetActivateResult(&hr_activate, &unknown);
		HRESULT result = SUCCEEDED(hr_op) ? hr_activate : hr_op;

		if (SUCCEEDED(result) && unknown)
			result = unknown->QueryInterface(
				__uuidof(IAudioClient), reinterpret_cast<void **>(&client_));

		if (unknown)
			unknown->Release();

		result_ = result;
		if (event_)
			SetEvent(event_);
		return result;
	}

private:
	HANDLE event_ = nullptr;
	IAudioClient *client_ = nullptr;
	HRESULT result_ = E_FAIL;
};

} // namespace

struct ProcessAudioSession::Impl {
	enum class State { Idle, Activating, Running, Failed };

	DWORD pid = 0;
	std::wstring exe;
	WORD channels = 2;
	DWORD mask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
	DWORD rate = 48000;

	State state = State::Idle;
	uint64_t retry_at_ns = 0;
	uint64_t frames_total = 0;
	float peak = 0.0f;
	uint32_t errors = 0;

	HANDLE done_event = nullptr; /* 由 handler 持有，这里只借用 */
	ComPtr<ActivationHandler> handler;
	ComPtr<IActivateAudioInterfaceAsyncOperation> op;

	ComPtr<IAudioClient> client;
	ComPtr<IAudioCaptureClient> capture;
	HANDLE frame_event = nullptr;

	/* 环形 FIFO，存交错 float32；容量按 500 ms 折算 */
	std::vector<float> fifo;
	size_t fifo_cap = 0; /* 帧 */
	size_t head = 0;     /* 帧下标 */
	size_t count = 0;    /* 已存帧数 */

	void release_activation()
	{
		if (done_event)
			done_event = nullptr; /* handler 析构时关掉 */
		handler.Reset();
		op.Reset();
	}

	void release_stream()
	{
		if (client) {
			client->Stop();
			client.Reset();
		}
		capture.Reset();
		if (frame_event) {
			CloseHandle(frame_event);
			frame_event = nullptr;
		}
	}

	void reset_fifo()
	{
		const size_t capacity = (size_t)((double)rate * FIFO_SECONDS);
		fifo_cap = std::max<size_t>(capacity, (size_t)rate / 4);
		fifo.assign(fifo_cap * channels, 0.0f);
		head = 0;
		count = 0;
	}

	void close_all()
	{
		release_stream();
		release_activation();
		state = State::Idle;
		fifo.clear();
		fifo_cap = 0;
		head = 0;
		count = 0;
	}

	void fail(uint32_t error_code)
	{
		release_stream();
		release_activation();
		state = State::Failed;
		retry_at_ns = os_gettime_ns() + RETRY_MS * 1000000ULL;
		errors++;
		if (errors <= 3) {
			obs_log(LOG_WARNING, "audio: session pid=%lu failed 0x%08lX, retry in %u s",
				(unsigned long)pid, (unsigned long)error_code,
				(unsigned)(RETRY_MS / 1000));
		}
	}

	/* ---------------- FIFO ---------------- */

	void push(const float *src, size_t frames)
	{
		if (!frames || !fifo_cap)
			return;
		if (frames > fifo_cap) {
			src += (frames - fifo_cap) * channels;
			frames = fifo_cap;
		}
		if (count + frames > fifo_cap) {
			const size_t drop = count + frames - fifo_cap;
			head = (head + drop) % fifo_cap;
			count -= drop;
		}

		const size_t tail = (head + count) % fifo_cap;
		const size_t first = std::min(frames, fifo_cap - tail);
		std::memcpy(&fifo[tail * channels], src, first * channels * sizeof(float));
		if (frames > first)
			std::memcpy(&fifo[0], src + first * channels,
				    (frames - first) * channels * sizeof(float));
		count += frames;
	}

	void push_silence(size_t frames)
	{
		if (!frames || !fifo_cap)
			return;
		if (frames > fifo_cap) {
			head = 0;
			count = 0;
			frames = fifo_cap;
		}
		if (count + frames > fifo_cap) {
			const size_t drop = count + frames - fifo_cap;
			head = (head + drop) % fifo_cap;
			count -= drop;
		}
		const size_t tail = (head + count) % fifo_cap;
		const size_t first = std::min(frames, fifo_cap - tail);
		std::memset(&fifo[tail * channels], 0, first * channels * sizeof(float));
		if (frames > first)
			std::memset(&fifo[0], 0, (frames - first) * channels * sizeof(float));
		count += frames;
	}

	/* ---------------- 状态机 ---------------- */

	bool begin_activation()
	{
		if (!pid)
			return false;

		release_stream();
		release_activation();

		WAVEFORMATEXTENSIBLE wf = {};
		wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
		wf.Format.nChannels = channels;
		wf.Format.nSamplesPerSec = rate;
		wf.Format.wBitsPerSample = 32;
		wf.Format.nBlockAlign = (WORD)(channels * 4);
		wf.Format.nAvgBytesPerSec = rate * wf.Format.nBlockAlign;
		wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
		wf.Samples.wValidBitsPerSample = 32;
		wf.dwChannelMask = mask;
		wf.SubFormat = SUBTYPE_FLOAT;
		format = wf;

		handler = Microsoft::WRL::Make<ActivationHandler>();
		if (!handler || !handler->event()) {
			fail(E_OUTOFMEMORY);
			return false;
		}
		done_event = handler->event();

		AUDIOCLIENT_ACTIVATION_PARAMS params = {};
		params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
		params.ProcessLoopbackParams.TargetProcessId = pid;
		params.ProcessLoopbackParams.ProcessLoopbackMode =
			PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;

		PROPVARIANT pv = {};
		pv.vt = VT_BLOB;
		pv.blob.cbSize = sizeof(params);
		pv.blob.pBlobData = reinterpret_cast<BYTE *>(&params);

		const HRESULT hr = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
							       __uuidof(IAudioClient), &pv,
							       handler.Get(), op.GetAddressOf());
		if (FAILED(hr)) {
			fail((uint32_t)hr);
			return false;
		}

		state = State::Activating;
		return true;
	}

	bool finish_activation()
	{
		IAudioClient *raw = nullptr;
		const HRESULT hr = handler->take_client(&raw);
		if (FAILED(hr) || !raw) {
			fail((uint32_t)(FAILED(hr) ? hr : E_FAIL));
			return false;
		}
		client.Attach(raw);

		const DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
		HRESULT hr2 = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, BUFFER_TIME_100NS, 0,
						 (WAVEFORMATEX *)&format, nullptr);
		if (SUCCEEDED(hr2)) {
			frame_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
			if (!frame_event)
				hr2 = E_OUTOFMEMORY;
		}
		if (SUCCEEDED(hr2))
			hr2 = client->SetEventHandle(frame_event);
		if (SUCCEEDED(hr2))
			hr2 = client->GetService(IID_PPV_ARGS(capture.GetAddressOf()));
		if (SUCCEEDED(hr2))
			hr2 = client->Start();

		if (FAILED(hr2) || !capture) {
			fail((uint32_t)(FAILED(hr2) ? hr2 : E_FAIL));
			return false;
		}

		reset_fifo();
		state = State::Running;
		errors = 0;
		obs_log(LOG_INFO, "audio: session pid=%lu is up (%u Hz, %u ch, tree mode)",
			(unsigned long)pid, (unsigned)rate, (unsigned)channels);
		return true;
	}

	/* 拉取新数据；返回 false 表示设备已失效需要重建 */
	bool pump()
	{
		UINT32 packet = 0;
		while (capture && SUCCEEDED(capture->GetNextPacketSize(&packet)) && packet > 0) {
			BYTE *data = nullptr;
			UINT32 frames = 0;
			DWORD buf_flags = 0;
			UINT64 dev_pos = 0;
			UINT64 qpc = 0;

			const HRESULT hr = capture->GetBuffer(&data, &frames, &buf_flags, &dev_pos, &qpc);
			if (FAILED(hr)) {
				if (hr == AUDCLNT_E_DEVICE_INVALIDATED ||
				    hr == AUDCLNT_E_SERVICE_NOT_RUNNING)
					return false;
				return true; /* 偶发错误，下一轮再说 */
			}

			if (frames) {
				if (buf_flags & AUDCLNT_BUFFERFLAGS_SILENT) {
					push_silence(frames);
					peak = 0.0f;
				} else {
					const float *src = reinterpret_cast<const float *>(data);
					const size_t samples = (size_t)frames * channels;
					float local_peak = 0.0f;
					for (size_t i = 0; i < samples; ++i) {
						const float v = std::fabs(src[i]);
						if (v > local_peak)
							local_peak = v;
					}
					peak = local_peak;
					push(src, frames);
				}
				frames_total += frames;
			}

			capture->ReleaseBuffer(frames);
		}
		return true;
	}

	WAVEFORMATEXTENSIBLE format = {};
};

ProcessAudioSession::ProcessAudioSession() : impl_(new Impl) {}

ProcessAudioSession::~ProcessAudioSession()
{
	if (impl_)
		impl_->close_all();
}

bool ProcessAudioSession::start(DWORD pid, enum speaker_layout speakers, DWORD rate)
{
	if (!impl_ || !pid)
		return false;
	impl_->pid = pid;
	impl_->channels = channel_count(speakers);
	impl_->mask = channel_mask(speakers);
	impl_->rate = rate ? rate : 48000;
	impl_->errors = 0;
	return impl_->begin_activation();
}

void ProcessAudioSession::service()
{
	if (!impl_)
		return;

	switch (impl_->state) {
	case Impl::State::Activating:
		if (WaitForSingleObject(impl_->done_event, 0) == WAIT_OBJECT_0)
			impl_->finish_activation();
		break;

	case Impl::State::Running:
		if (!process_alive(impl_->pid)) {
			impl_->fail(ERROR_PROCESS_ABORTED);
			obs_log(LOG_INFO, "audio: session pid=%lu ended (process exited)",
				(unsigned long)impl_->pid);
			break;
		}
		if (!impl_->pump()) {
			impl_->fail(AUDCLNT_E_DEVICE_INVALIDATED);
			obs_log(LOG_INFO, "audio: session pid=%lu lost its device",
				(unsigned long)impl_->pid);
		}
		break;

	case Impl::State::Failed:
		if (os_gettime_ns() >= impl_->retry_at_ns)
			impl_->begin_activation();
		break;

	case Impl::State::Idle:
		break;
	}
}

size_t ProcessAudioSession::read(float *dst, size_t frames)
{
	if (!impl_ || !frames)
		return 0;

	const size_t ch = impl_->channels;
	std::fill(dst, dst + frames * ch, 0.0f);

	if (impl_->state != Impl::State::Running || !impl_->count)
		return 0;

	const size_t n = std::min(frames, impl_->count);
	const size_t first = std::min(n, impl_->fifo_cap - impl_->head);
	std::memcpy(dst, &impl_->fifo[impl_->head * ch], first * ch * sizeof(float));
	if (n > first)
		std::memcpy(dst + first * ch, &impl_->fifo[0],
			    (n - first) * ch * sizeof(float));

	impl_->head = (impl_->head + n) % impl_->fifo_cap;
	impl_->count -= n;
	return n;
}

void ProcessAudioSession::discard(size_t frames)
{
	if (!impl_ || !impl_->count)
		return;
	const size_t n = std::min(frames, impl_->count);
	impl_->head = (impl_->head + n) % impl_->fifo_cap;
	impl_->count -= n;
}

size_t ProcessAudioSession::buffered_frames() const
{
	return impl_ ? impl_->count : 0;
}

size_t ProcessAudioSession::capacity_frames() const
{
	return impl_ ? impl_->fifo_cap : 0;
}

bool ProcessAudioSession::running() const
{
	return impl_ && impl_->state == Impl::State::Running;
}

bool ProcessAudioSession::failed() const
{
	return impl_ && impl_->state == Impl::State::Failed;
}

bool ProcessAudioSession::active() const
{
	return impl_ && (impl_->state == Impl::State::Activating ||
			 impl_->state == Impl::State::Running || impl_->state == Impl::State::Failed);
}

float ProcessAudioSession::peak() const
{
	return impl_ ? impl_->peak : 0.0f;
}

void ProcessAudioSession::reset_peak()
{
	if (impl_)
		impl_->peak = 0.0f;
}

uint64_t ProcessAudioSession::frames_total() const
{
	return impl_ ? impl_->frames_total : 0;
}

DWORD ProcessAudioSession::pid() const
{
	return impl_ ? impl_->pid : 0;
}

void ProcessAudioSession::set_pid(DWORD pid)
{
	if (impl_)
		impl_->pid = pid;
}

const std::wstring &ProcessAudioSession::exe() const
{
	static const std::wstring empty;
	return impl_ ? impl_->exe : empty;
}

void ProcessAudioSession::set_exe(const std::wstring &exe)
{
	if (impl_)
		impl_->exe = exe;
}

const char *ProcessAudioSession::state_name() const
{
	if (!impl_)
		return "idle";
	switch (impl_->state) {
	case Impl::State::Idle:
		return "idle";
	case Impl::State::Activating:
		return "activating";
	case Impl::State::Running:
		return "running";
	case Impl::State::Failed:
		return "failed";
	}
	return "?";
}
