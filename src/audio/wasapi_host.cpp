#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include "audio/wasapi_host.h"

#include <windows.h>
#include <objbase.h>
#include <initguid.h>
#include <propkey.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>
#include <propvarutil.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace winxnu::audio {
namespace {

constexpr double kTwoPi = 6.28318530717958647692;

std::wstring utf8_to_wide(const std::string& str) {
    if (str.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, str.data(), static_cast<int>(str.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, str.data(), static_cast<int>(str.size()), out.data(), needed);
    return out;
}

std::string wide_to_utf8(const wchar_t* wide) {
    if (wide == nullptr || wide[0] == L'\0') {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) {
        return {};
    }
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

class ComScope {
public:
    ComScope() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(hr)) {
            uninit_ = true;
        }
    }
    ~ComScope() {
        if (uninit_) {
            CoUninitialize();
        }
    }
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;

private:
    bool uninit_ = false;
};

template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;

    T* get() const noexcept { return ptr_; }
    T* operator->() const noexcept { return ptr_; }
    T** put() noexcept {
        reset();
        return &ptr_;
    }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }

    void reset() noexcept {
        if (ptr_ != nullptr) {
            ptr_->Release();
            ptr_ = nullptr;
        }
    }

private:
    T* ptr_ = nullptr;
};

} // namespace

WasapiAudioHost::WasapiAudioHost(size_t ring_frames)
    : capacity_frames_(ring_frames > 0 ? ring_frames : kDefaultRingFrames),
      buffer_(capacity_frames_ * kDefaultChannels, 0.0f) {}

std::vector<AudioDeviceInfo> enumerate_endpoints(EDataFlow flow) {
    std::vector<AudioDeviceInfo> devices;
    ComScope com;

    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator),
        nullptr,
        CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator),
        reinterpret_cast<void**>(enumerator.put()));
    if (FAILED(hr) || !enumerator) {
        return devices;
    }

    std::wstring default_id;
    ComPtr<IMMDevice> default_dev;
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(flow, eConsole, default_dev.put())) && default_dev) {
        LPWSTR raw_id = nullptr;
        if (SUCCEEDED(default_dev->GetId(&raw_id)) && raw_id != nullptr) {
            default_id = raw_id;
            CoTaskMemFree(raw_id);
        }
    }

    ComPtr<IMMDeviceCollection> collection;
    hr = enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, collection.put());
    if (FAILED(hr) || !collection) {
        return devices;
    }

    UINT count = 0;
    if (FAILED(collection->GetCount(&count))) {
        return devices;
    }

    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        if (FAILED(collection->Item(i, device.put())) || !device) {
            continue;
        }

        AudioDeviceInfo info{};
        LPWSTR raw_id = nullptr;
        if (SUCCEEDED(device->GetId(&raw_id)) && raw_id != nullptr) {
            info.id = wide_to_utf8(raw_id);
            info.is_default = (!default_id.empty() && default_id == raw_id);
            CoTaskMemFree(raw_id);
        }

        ComPtr<IPropertyStore> props;
        if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, props.put())) && props) {
            PROPVARIANT name_var;
            PropVariantInit(&name_var);
            if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &name_var))) {
                if (name_var.vt == VT_LPWSTR && name_var.pwszVal != nullptr) {
                    info.name = wide_to_utf8(name_var.pwszVal);
                }
                PropVariantClear(&name_var);
            }
        }

        if (info.name.empty()) {
            info.name = info.id;
        }
        devices.push_back(std::move(info));
    }

    return devices;
}

std::vector<AudioDeviceInfo> WasapiAudioHost::enumerate_render_devices() {
    return enumerate_endpoints(eRender);
}

std::vector<AudioDeviceInfo> WasapiAudioHost::enumerate_capture_devices() {
    return enumerate_endpoints(eCapture);
}

bool WasapiAudioHost::query_default_mix_format(AudioMixFormat& out_format, std::string* out_error) {
    out_format = AudioMixFormat{};
    ComScope com;

    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator),
        nullptr,
        CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator),
        reinterpret_cast<void**>(enumerator.put()));
    if (FAILED(hr) || !enumerator) {
        if (out_error != nullptr) {
            *out_error = "CoCreateInstance(MMDeviceEnumerator) failed";
        }
        return false;
    }

    ComPtr<IMMDevice> device;
    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.put());
    if (FAILED(hr) || !device) {
        if (out_error != nullptr) {
            *out_error = "No default audio render endpoint";
        }
        return false;
    }

    ComPtr<IAudioClient> client;
    hr = device->Activate(
        __uuidof(IAudioClient),
        CLSCTX_ALL,
        nullptr,
        reinterpret_cast<void**>(client.put()));
    if (FAILED(hr) || !client) {
        if (out_error != nullptr) {
            *out_error = "IMMDevice::Activate(IAudioClient) failed";
        }
        return false;
    }

    WAVEFORMATEX* pwfx = nullptr;
    hr = client->GetMixFormat(&pwfx);
    if (FAILED(hr) || pwfx == nullptr) {
        if (out_error != nullptr) {
            *out_error = "IAudioClient::GetMixFormat failed";
        }
        return false;
    }

    out_format.sample_rate = pwfx->nSamplesPerSec;
    out_format.channels = pwfx->nChannels;
    out_format.bits_per_sample = pwfx->wBitsPerSample;
    out_format.is_float = (pwfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT);

    if (pwfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE && pwfx->cbSize >= 22) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(pwfx);
        out_format.is_float = (ext->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) != 0;
    }

    CoTaskMemFree(pwfx);
    return true;
}

AudioPlaybackResult WasapiAudioHost::render_shared_mode_frames(
    uint32_t duration_ms,
    float frequency_hz,
    float gain,
    const std::string& device_id) {
    AudioPlaybackResult result{};
    ComScope com;

    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator),
        nullptr,
        CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator),
        reinterpret_cast<void**>(enumerator.put()));
    if (FAILED(hr) || !enumerator) {
        result.error = "CoCreateInstance(MMDeviceEnumerator) failed";
        return result;
    }

    ComPtr<IMMDevice> device;
    if (!device_id.empty()) {
        const std::wstring wide_id = utf8_to_wide(device_id);
        hr = enumerator->GetDevice(wide_id.c_str(), device.put());
    } else {
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.put());
    }
    if (FAILED(hr) || !device) {
        result.error = "Unable to open audio render endpoint";
        return result;
    }

    ComPtr<IPropertyStore> props;
    if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, props.put())) && props) {
        PROPVARIANT name_var;
        PropVariantInit(&name_var);
        if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &name_var))) {
            if (name_var.vt == VT_LPWSTR && name_var.pwszVal != nullptr) {
                result.device_name = wide_to_utf8(name_var.pwszVal);
            }
            PropVariantClear(&name_var);
        }
    }

    ComPtr<IAudioClient> client;
    hr = device->Activate(
        __uuidof(IAudioClient),
        CLSCTX_ALL,
        nullptr,
        reinterpret_cast<void**>(client.put()));
    if (FAILED(hr) || !client) {
        result.error = "IMMDevice::Activate(IAudioClient) failed";
        return result;
    }

    WAVEFORMATEX* pwfx = nullptr;
    hr = client->GetMixFormat(&pwfx);
    if (FAILED(hr) || pwfx == nullptr) {
        result.error = "IAudioClient::GetMixFormat failed";
        return result;
    }

    const uint32_t sample_rate = pwfx->nSamplesPerSec;
    const uint16_t channels = pwfx->nChannels;
    const uint16_t bits = pwfx->wBitsPerSample;
    bool is_float = (pwfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT);
    if (pwfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE && pwfx->cbSize >= 22) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(pwfx);
        is_float = (ext->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) != 0;
    }

    result.sample_rate = sample_rate;
    result.channels = channels;

    const REFERENCE_TIME hns_requested = static_cast<REFERENCE_TIME>(duration_ms) * 10000LL;
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, hns_requested, 0, pwfx, nullptr);
    CoTaskMemFree(pwfx);
    if (FAILED(hr)) {
        result.error = "IAudioClient::Initialize(SHARED) failed";
        return result;
    }

    UINT32 buffer_frames = 0;
    hr = client->GetBufferSize(&buffer_frames);
    if (FAILED(hr) || buffer_frames == 0) {
        result.error = "IAudioClient::GetBufferSize failed";
        return result;
    }

    ComPtr<IAudioRenderClient> render_client;
    hr = client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(render_client.put()));
    if (FAILED(hr) || !render_client) {
        result.error = "IAudioClient::GetService(IAudioRenderClient) failed";
        return result;
    }

    const uint32_t target_frames = static_cast<uint32_t>(
        (static_cast<uint64_t>(sample_rate) * static_cast<uint64_t>(duration_ms)) / 1000ULL);
    const uint32_t frames_to_write = std::min(buffer_frames, std::max<uint32_t>(target_frames, 1U));

    BYTE* data = nullptr;
    hr = render_client->GetBuffer(frames_to_write, &data);
    if (FAILED(hr) || data == nullptr) {
        result.error = "IAudioRenderClient::GetBuffer failed";
        return result;
    }

    if (gain == 0.0f) {
        const size_t bytes = static_cast<size_t>(frames_to_write) * channels * (bits / 8U);
        std::memset(data, 0, bytes);
    } else {
        for (uint32_t i = 0; i < frames_to_write; ++i) {
            const double t = static_cast<double>(i) / static_cast<double>(sample_rate);
            const float sample = static_cast<float>(std::sin(kTwoPi * static_cast<double>(frequency_hz) * t)) * gain;
            if (is_float && bits == 32) {
                auto* out = reinterpret_cast<float*>(data);
                for (uint16_t ch = 0; ch < channels; ++ch) {
                    out[static_cast<size_t>(i) * channels + ch] = sample;
                }
            } else if (!is_float && bits == 16) {
                auto* out = reinterpret_cast<int16_t*>(data);
                const float clamped = std::clamp(sample, -1.0f, 1.0f);
                const auto pcm16 = static_cast<int16_t>(clamped * 32767.0f);
                for (uint16_t ch = 0; ch < channels; ++ch) {
                    out[static_cast<size_t>(i) * channels + ch] = pcm16;
                }
            } else if (!is_float && bits == 32) {
                auto* out = reinterpret_cast<int32_t*>(data);
                const float clamped = std::clamp(sample, -1.0f, 1.0f);
                const auto pcm32 = static_cast<int32_t>(static_cast<double>(clamped) * 2147483647.0);
                for (uint16_t ch = 0; ch < channels; ++ch) {
                    out[static_cast<size_t>(i) * channels + ch] = pcm32;
                }
            }
        }
    }

    hr = render_client->ReleaseBuffer(frames_to_write, gain == 0.0f ? AUDCLNT_BUFFERFLAGS_SILENT : 0);
    if (FAILED(hr)) {
        result.error = "IAudioRenderClient::ReleaseBuffer failed";
        return result;
    }

    hr = client->Start();
    if (FAILED(hr)) {
        result.error = "IAudioClient::Start failed";
        return result;
    }

    Sleep(duration_ms);
    client->Stop();

    result.ok = true;
    result.frames_rendered = frames_to_write;
    return result;
}

size_t WasapiAudioHost::write_frames(const float* interleaved_stereo, size_t frame_count) {
    if (interleaved_stereo == nullptr || frame_count == 0 || capacity_frames_ == 0) {
        return 0;
    }
    const size_t to_write = std::min(frame_count, free_frames());
    if (to_write == 0) {
        return 0;
    }

    const size_t first_frames = std::min(to_write, capacity_frames_ - write_pos_);
    std::memcpy(
        buffer_.data() + write_pos_ * kDefaultChannels,
        interleaved_stereo,
        first_frames * kDefaultChannels * sizeof(float));

    const size_t remaining_frames = to_write - first_frames;
    if (remaining_frames > 0) {
        std::memcpy(
            buffer_.data(),
            interleaved_stereo + first_frames * kDefaultChannels,
            remaining_frames * kDefaultChannels * sizeof(float));
    }

    write_pos_ = (write_pos_ + to_write) % capacity_frames_;
    count_frames_ += to_write;
    return to_write;
}

size_t WasapiAudioHost::read_frames(float* out_interleaved_stereo, size_t frame_count) {
    if (out_interleaved_stereo == nullptr || frame_count == 0 || capacity_frames_ == 0) {
        return 0;
    }
    const size_t to_read = std::min(frame_count, count_frames_);
    if (to_read == 0) {
        return 0;
    }

    const size_t first_frames = std::min(to_read, capacity_frames_ - read_pos_);
    std::memcpy(
        out_interleaved_stereo,
        buffer_.data() + read_pos_ * kDefaultChannels,
        first_frames * kDefaultChannels * sizeof(float));

    const size_t remaining_frames = to_read - first_frames;
    if (remaining_frames > 0) {
        std::memcpy(
            out_interleaved_stereo + first_frames * kDefaultChannels,
            buffer_.data(),
            remaining_frames * kDefaultChannels * sizeof(float));
    }

    read_pos_ = (read_pos_ + to_read) % capacity_frames_;
    count_frames_ -= to_read;
    return to_read;
}

size_t WasapiAudioHost::available_frames() const noexcept {
    return count_frames_;
}

size_t WasapiAudioHost::free_frames() const noexcept {
    return capacity_frames_ - count_frames_;
}

void WasapiAudioHost::clear() noexcept {
    read_pos_ = 0;
    write_pos_ = 0;
    count_frames_ = 0;
}

} // namespace winxnu::audio
