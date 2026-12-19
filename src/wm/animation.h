// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "wm/wm_protocol.h"

namespace winxnu::wm {

enum class TimingFunctionKind : std::uint8_t {
    Linear = 0,
    EaseIn = 1,
    EaseOut = 2,
    EaseInOut = 3,
    Default = 4,
    CubicBezier = 5,
};

struct TimingFunction {
    TimingFunctionKind kind = TimingFunctionKind::Default;
    float p1x = 0.25f;
    float p1y = 0.1f;
    float p2x = 0.25f;
    float p2y = 1.0f;

    [[nodiscard]] static constexpr TimingFunction linear() noexcept {
        return TimingFunction{TimingFunctionKind::Linear, 0.0f, 0.0f, 1.0f, 1.0f};
    }

    [[nodiscard]] static constexpr TimingFunction ease_in() noexcept {
        return TimingFunction{TimingFunctionKind::EaseIn, 0.42f, 0.0f, 1.0f, 1.0f};
    }

    [[nodiscard]] static constexpr TimingFunction ease_out() noexcept {
        return TimingFunction{TimingFunctionKind::EaseOut, 0.0f, 0.0f, 0.58f, 1.0f};
    }

    [[nodiscard]] static constexpr TimingFunction ease_in_out() noexcept {
        return TimingFunction{TimingFunctionKind::EaseInOut, 0.42f, 0.0f, 0.58f, 1.0f};
    }

    [[nodiscard]] static constexpr TimingFunction standard_default() noexcept {
        return TimingFunction{TimingFunctionKind::Default, 0.25f, 0.1f, 0.25f, 1.0f};
    }

    [[nodiscard]] static constexpr TimingFunction cubic_bezier(float x1, float y1, float x2, float y2) noexcept {
        return TimingFunction{
            TimingFunctionKind::CubicBezier,
            std::clamp(x1, 0.0f, 1.0f),
            y1,
            std::clamp(x2, 0.0f, 1.0f),
            y2,
        };
    }

    [[nodiscard]] float evaluate(float t) const noexcept;
};

struct SpringParams {
    double mass = 1.0;
    double stiffness = 100.0;
    double damping = 10.0;
    double initial_velocity = 0.0;

    [[nodiscard]] double evaluate(double t) const noexcept;
    [[nodiscard]] double settling_duration() const noexcept;
};

enum class AnimationValueKind : std::uint8_t {
    Float = 0,
    Point = 1,
    Rect = 2,
    Color = 3,
    Transform = 4,
};

using AnimationValue = std::variant<float, PointF, RectF, ColorF, Transform4x4>;

[[nodiscard]] AnimationValue lerp_animation_value(
    const AnimationValue& from,
    const AnimationValue& to,
    float t) noexcept;

enum class AnimationFillMode : std::uint8_t {
    Removed = 0,
    Forwards = 1,
    Backwards = 2,
    Both = 3,
};

enum class CATransitionType : std::uint8_t {
    Fade = 0,
    MoveIn = 1,
    Push = 2,
    Reveal = 3,
};

enum class CATransitionSubtype : std::uint8_t {
    FromLeft = 0,
    FromRight = 1,
    FromTop = 2,
    FromBottom = 3,
};

struct CAAnimation {
    std::string key;
    std::string key_path;
    double begin_time = 0.0;
    double duration = 0.25;
    float repeat_count = 1.0f;
    bool autoreverses = false;
    bool removed_on_completion = true;
    AnimationFillMode fill_mode = AnimationFillMode::Forwards;
    TimingFunction timing_function = TimingFunction::standard_default();

    virtual ~CAAnimation() = default;

    [[nodiscard]] double effective_duration() const noexcept;
    [[nodiscard]] double compute_progress(double now_sec, bool& out_active, bool& out_finished) const noexcept;
    [[nodiscard]] virtual bool sample(double now_sec, AnimationValue& out_value, bool& out_finished) const = 0;
    [[nodiscard]] virtual std::unique_ptr<CAAnimation> clone() const = 0;
};

struct CABasicAnimation : CAAnimation {
    AnimationValue from_value = 0.0f;
    AnimationValue to_value = 1.0f;
    bool has_from_value = false;
    bool has_to_value = true;

    [[nodiscard]] bool sample(double now_sec, AnimationValue& out_value, bool& out_finished) const override;
    [[nodiscard]] std::unique_ptr<CAAnimation> clone() const override;
};

struct CAKeyframeAnimation : CAAnimation {
    std::vector<AnimationValue> values;
    std::vector<float> key_times;
    std::vector<TimingFunction> timing_functions;

    [[nodiscard]] bool sample(double now_sec, AnimationValue& out_value, bool& out_finished) const override;
    [[nodiscard]] std::unique_ptr<CAAnimation> clone() const override;
};

struct CASpringAnimation : CAAnimation {
    AnimationValue from_value = 0.0f;
    AnimationValue to_value = 1.0f;
    SpringParams spring{};

    CASpringAnimation() {
        duration = spring.settling_duration();
    }

    void sync_settling_duration() noexcept {
        duration = spring.settling_duration();
    }

    [[nodiscard]] bool sample(double now_sec, AnimationValue& out_value, bool& out_finished) const override;
    [[nodiscard]] std::unique_ptr<CAAnimation> clone() const override;
};

struct CAAnimationGroup : CAAnimation {
    std::vector<std::unique_ptr<CAAnimation>> animations;

    CAAnimationGroup() = default;
    CAAnimationGroup(const CAAnimationGroup& other);
    CAAnimationGroup& operator=(const CAAnimationGroup& other);
    CAAnimationGroup(CAAnimationGroup&&) noexcept = default;
    CAAnimationGroup& operator=(CAAnimationGroup&&) noexcept = default;

    [[nodiscard]] bool sample(double now_sec, AnimationValue& out_value, bool& out_finished) const override;
    [[nodiscard]] std::unique_ptr<CAAnimation> clone() const override;
};

struct CATransition : CAAnimation {
    CATransitionType type = CATransitionType::Fade;
    CATransitionSubtype subtype = CATransitionSubtype::FromLeft;
    float start_progress = 0.0f;
    float end_progress = 1.0f;

    CATransition() {
        key_path = "transition";
    }

    [[nodiscard]] bool sample(double now_sec, AnimationValue& out_value, bool& out_finished) const override;
    [[nodiscard]] std::unique_ptr<CAAnimation> clone() const override;
};

class DisplayLink {
public:
    explicit DisplayLink(double refresh_hz = 60.0) noexcept;

    [[nodiscard]] double now_sec() const noexcept;
    [[nodiscard]] double last_dt_sec() const noexcept;
    [[nodiscard]] double refresh_hz() const noexcept;
    [[nodiscard]] std::uint64_t frame_index() const noexcept;

    void set_refresh_hz(double refresh_hz) noexcept;
    void set_use_dwm_flush(bool enabled) noexcept;
    void reset(double start_sec = 0.0) noexcept;

    // Deterministic virtual clock step for unit tests and offline rendering.
    double advance(double dt_sec) noexcept;

    // Wall-clock tick using QueryPerformanceCounter and optional DwmFlush.
    double wait_next_frame() noexcept;

private:
    double refresh_hz_ = 60.0;
    double current_sec_ = 0.0;
    double last_dt_sec_ = 0.0;
    std::uint64_t frame_index_ = 0;
    std::int64_t qpc_freq_ = 0;
    std::int64_t qpc_start_ = 0;
    bool use_dwm_flush_ = false;
    bool wall_clock_initialized_ = false;
};

} // namespace winxnu::wm
