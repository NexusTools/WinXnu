#include "audio/wasapi_host.h"

#include <cstdio>
#include <cstring>
#include <string>

int main(int argc, char** argv) {
    bool probe_mode = false;
    bool test_tone = false;
    for (int i = 1; i < argc; ++i) {
        if (argv[i] == nullptr) {
            continue;
        }
        if (std::strcmp(argv[i], "--probe") == 0) {
            probe_mode = true;
        } else if (std::strcmp(argv[i], "--test-tone") == 0) {
            test_tone = true;
        }
    }

    if (test_tone) {
        const auto res = winxnu::audio::WasapiAudioHost::render_shared_mode_frames(250, 523.25f, 0.12f);
        if (res.ok) {
            std::printf("winxnu-audio-host: test-tone OK (%u frames @ %u Hz, %u ch on %s)\n",
                        res.frames_rendered,
                        res.sample_rate,
                        static_cast<unsigned>(res.channels),
                        res.device_name.c_str());
            return 0;
        }
        std::fprintf(stderr, "winxnu-audio-host: test-tone FAILED (%s)\n", res.error.c_str());
        return 1;
    }

    if (probe_mode) {
        const auto render_devices = winxnu::audio::WasapiAudioHost::enumerate_render_devices();
        std::printf("winxnu-audio-host: %zu render endpoint(s)\n", render_devices.size());
        for (const auto& dev : render_devices) {
            std::printf("  [%s] %s (%s)\n",
                        dev.is_default ? "default" : "active",
                        dev.name.c_str(),
                        dev.id.c_str());
        }

        const auto capture_devices = winxnu::audio::WasapiAudioHost::enumerate_capture_devices();
        std::printf("winxnu-audio-host: %zu capture endpoint(s)\n", capture_devices.size());
        for (const auto& dev : capture_devices) {
            std::printf("  [%s] %s (%s)\n",
                        dev.is_default ? "default" : "active",
                        dev.name.c_str(),
                        dev.id.c_str());
        }

        winxnu::audio::AudioMixFormat fmt{};
        std::string err;
        if (winxnu::audio::WasapiAudioHost::query_default_mix_format(fmt, &err)) {
            std::printf("  mix_format: %u Hz, %u ch, %u-bit %s\n",
                        fmt.sample_rate,
                        static_cast<unsigned>(fmt.channels),
                        static_cast<unsigned>(fmt.bits_per_sample),
                        fmt.is_float ? "float" : "pcm");
        } else {
            std::printf("  mix_format: unavailable (%s)\n", err.c_str());
        }

        const auto render_res = winxnu::audio::WasapiAudioHost::render_shared_mode_frames(30, 0.0f, 0.0f);
        if (render_res.ok) {
            std::printf("  shared_mode_render: OK (%u frames @ %u Hz, %u ch)\n",
                        render_res.frames_rendered,
                        render_res.sample_rate,
                        static_cast<unsigned>(render_res.channels));
        } else {
            std::printf("  shared_mode_render: unavailable (%s)\n", render_res.error.c_str());
        }
        return 0;
    }

    std::printf("winxnu-audio-host: use --probe or --test-tone\n");
    return 0;
}
