#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace winxnu::audio {

struct AudioDeviceInfo {
    std::string id;
    std::string name;
    bool is_default = false;
};

struct AudioMixFormat {
    uint32_t sample_rate = 0;
    uint16_t channels = 0;
    uint16_t bits_per_sample = 0;
    bool is_float = false;
};

struct AudioPlaybackResult {
    bool ok = false;
    uint32_t sample_rate = 0;
    uint16_t channels = 0;
    uint32_t frames_rendered = 0;
    std::string device_name;
    std::string error;
};

class WasapiAudioHost {
public:
    static constexpr uint32_t kDefaultSampleRate = 48000;
    static constexpr uint16_t kDefaultChannels = 2;
    static constexpr size_t kDefaultRingFrames = 4096;

    explicit WasapiAudioHost(size_t ring_frames = kDefaultRingFrames);
    ~WasapiAudioHost() = default;

    WasapiAudioHost(const WasapiAudioHost&) = delete;
    WasapiAudioHost& operator=(const WasapiAudioHost&) = delete;
    WasapiAudioHost(WasapiAudioHost&&) noexcept = default;
    WasapiAudioHost& operator=(WasapiAudioHost&&) noexcept = default;

    // Enumerate active Windows Core Audio render endpoints via IMMDeviceEnumerator.
    static std::vector<AudioDeviceInfo> enumerate_render_devices();

    // Enumerate active Windows Core Audio capture endpoints via IMMDeviceEnumerator.
    static std::vector<AudioDeviceInfo> enumerate_capture_devices();

    // Query the default render endpoint's shared-mode mix format via IAudioClient.
    static bool query_default_mix_format(AudioMixFormat& out_format, std::string* out_error = nullptr);

    // Render shared-mode sine wave frames (or silence when gain == 0.0f) to default or specified endpoint.
    static AudioPlaybackResult render_shared_mode_frames(
        uint32_t duration_ms,
        float frequency_hz,
        float gain,
        const std::string& device_id = {});

    // 48 kHz stereo float32 ring buffer operations (interleaved L/R samples).
    size_t write_frames(const float* interleaved_stereo, size_t frame_count);
    size_t read_frames(float* out_interleaved_stereo, size_t frame_count);
    size_t available_frames() const noexcept;
    size_t free_frames() const noexcept;
    size_t capacity_frames() const noexcept { return capacity_frames_; }
    void clear() noexcept;

private:
    size_t capacity_frames_ = 0;
    std::vector<float> buffer_;
    size_t read_pos_ = 0;
    size_t write_pos_ = 0;
    size_t count_frames_ = 0;
};

} // namespace winxnu::audio
