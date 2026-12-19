// SPDX-License-Identifier: GPL-3.0-or-later
#include "wm/animation.h"

#include <algorithm>
#include <cmath>
#include <limits>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>

namespace winxnu::wm {

namespace {

[[nodiscard]] float sample_cubic(float u, float p1, float p2) noexcept {
    const float inv = 1.0f - u;
    return 3.0f * inv * inv * u * p1 +
           3.0f * inv * u * u * p2 +
           u * u * u;
}

[[nodiscard]] float sample_cubic_derivative(float u, float p1, float p2) noexcept {
    const float inv = 1.0f - u;
    return 3.0f * inv * inv * p1 +
           6.0f * inv * u * (p2 - p1) +
           3.0f * u * u * (1.0f - p2);
}

[[nodiscard]] float solve_bezier_x(float x, float p1x, float p2x) noexcept {
    // Newton-Raphson iterations with bisection fallback.
    float u = std::clamp(x, 0.0f, 1.0f);
    for (int i = 0; i < 8; ++i) {
        const float err = sample_cubic(u, p1x, p2x) - x;
        if (std::fabs(err) < 1e-6f) {
            return u;
        }
        const float dx = sample_cubic_derivative(u, p1x, p2x);
        if (std::fabs(dx) < 1e-6f) {
            break;
        }
        u = std::clamp(u - err / dx, 0.0f, 1.0f);
    }

    float lo = 0.0f;
    float hi = 1.0f;
    u = std::clamp(x, 0.0f, 1.0f);
    for (int i = 0; i < 16; ++i) {
        const float sample = sample_cubic(u, p1x, p2x);
        if (std::fabs(sample - x) < 1e-6f) {
            break;
        }
        if (sample < x) {
            lo = u;
        } else {
            hi = u;
        }
        u = 0.5f * (lo + hi);
    }
    return u;
}

} // namespace

float TimingFunction::evaluate(float t) const noexcept {
    if (t <= 0.0f) {
        return 0.0f;
    }
    if (t >= 1.0f) {
        return 1.0f;
    }
    if (kind == TimingFunctionKind::Linear) {
        return t;
    }
    const float u = solve_bezier_x(t, p1x, p2x);
    return sample_cubic(u, p1y, p2y);
}

double SpringParams::evaluate(double t) const noexcept {
    if (t <= 0.0) {
        return 0.0;
    }
    const double m = (mass > 1e-6) ? mass : 1.0;
    const double k = (stiffness > 1e-6) ? stiffness : 100.0;
    const double c = (damping >= 0.0) ? damping : 0.0;

    const double w0 = std::sqrt(k / m);
    const double zeta = c / (2.0 * std::sqrt(k * m));

    // Normalized displacement from 0 -> 1: x(0) = -1, x'(0) = initial_velocity.
    constexpr double x0 = -1.0;
    const double v0 = initial_velocity;

    double displacement = 0.0;
    if (zeta < 1.0 - 1e-6) {
        // Underdamped
        const double wd = w0 * std::sqrt(1.0 - zeta * zeta);
        const double a = x0;
        const double b = (zeta * w0 * x0 + v0) / wd;
        displacement = std::exp(-zeta * w0 * t) * (a * std::cos(wd * t) + b * std::sin(wd * t));
    } else if (zeta > 1.0 + 1e-6) {
        // Overdamped
        const double sq = std::sqrt(zeta * zeta - 1.0);
        const double r1 = -w0 * (zeta - sq);
        const double r2 = -w0 * (zeta + sq);
        const double c2 = (v0 - r1 * x0) / (r2 - r1);
        const double c1 = x0 - c2;
        displacement = c1 * std::exp(r1 * t) + c2 * std::exp(r2 * t);
    } else {
        // Critically damped
        const double a = x0;
        const double b = v0 + w0 * x0;
        displacement = std::exp(-w0 * t) * (a + b * t);
    }

    return 1.0 + displacement;
}

double SpringParams::settling_duration() const noexcept {
    const double m = (mass > 1e-6) ? mass : 1.0;
    const double k = (stiffness > 1e-6) ? stiffness : 100.0;
    const double c = (damping >= 0.0) ? damping : 0.0;

    const double w0 = std::sqrt(k / m);
    const double zeta = c / (2.0 * std::sqrt(k * m));
    if (zeta <= 1e-4) {
        return 10.0;
    }

    double decay_rate = zeta * w0;
    if (zeta > 1.0) {
        decay_rate = w0 * (zeta - std::sqrt(zeta * zeta - 1.0));
    }
    const double est = -std::log(0.001) / std::max(decay_rate, 1e-4);
    return std::clamp(est, 0.05, 10.0);
}

AnimationValue lerp_animation_value(
    const AnimationValue& from,
    const AnimationValue& to,
    float t) noexcept {
    if (from.index() != to.index()) {
        return (t < 0.5f) ? from : to;
    }

    switch (from.index()) {
        case 0: {
            const float a = std::get<float>(from);
            const float b = std::get<float>(to);
            return a + (b - a) * t;
        }
        case 1: {
            const auto& a = std::get<PointF>(from);
            const auto& b = std::get<PointF>(to);
            return PointF{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
        }
        case 2: {
            const auto& a = std::get<RectF>(from);
            const auto& b = std::get<RectF>(to);
            return RectF{
                a.x + (b.x - a.x) * t,
                a.y + (b.y - a.y) * t,
                a.w + (b.w - a.w) * t,
                a.h + (b.h - a.h) * t,
            };
        }
        case 3:
            return ColorF::lerp(std::get<ColorF>(from), std::get<ColorF>(to), t);
        case 4:
            return Transform4x4::lerp(std::get<Transform4x4>(from), std::get<Transform4x4>(to), t);
        default:
            return to;
    }
}

double CAAnimation::effective_duration() const noexcept {
    const double d = std::max(duration, 0.0);
    const double repeats = std::max(static_cast<double>(repeat_count), 0.0);
    const double factor = autoreverses ? 2.0 : 1.0;
    return d * repeats * factor;
}

double CAAnimation::compute_progress(double now_sec, bool& out_active, bool& out_finished) const noexcept {
    out_active = false;
    out_finished = false;

    const double elapsed = now_sec - begin_time;
    if (elapsed < 0.0) {
        if (fill_mode == AnimationFillMode::Backwards || fill_mode == AnimationFillMode::Both) {
            out_active = true;
            return 0.0;
        }
        return 0.0;
    }

    const double d = std::max(duration, 1e-9);
    const double total = effective_duration();
    if (repeat_count > 0.0f && elapsed >= total) {
        out_finished = true;
        if (fill_mode == AnimationFillMode::Forwards || fill_mode == AnimationFillMode::Both) {
            out_active = true;
            return autoreverses ? 0.0 : 1.0;
        }
        return autoreverses ? 0.0 : 1.0;
    }

    out_active = true;
    const double cycle_len = autoreverses ? (2.0 * d) : d;
    double cycle_pos = std::fmod(elapsed, cycle_len);
    if (cycle_pos < 0.0) {
        cycle_pos += cycle_len;
    }

    if (autoreverses && cycle_pos > d) {
        return std::clamp((2.0 * d - cycle_pos) / d, 0.0, 1.0);
    }
    return std::clamp(cycle_pos / d, 0.0, 1.0);
}

bool CABasicAnimation::sample(double now_sec, AnimationValue& out_value, bool& out_finished) const {
    bool active = false;
    const double linear_t = compute_progress(now_sec, active, out_finished);
    if (!active) {
        return false;
    }
    const float eased = timing_function.evaluate(static_cast<float>(linear_t));
    out_value = lerp_animation_value(from_value, to_value, eased);
    return true;
}

std::unique_ptr<CAAnimation> CABasicAnimation::clone() const {
    return std::make_unique<CABasicAnimation>(*this);
}

bool CAKeyframeAnimation::sample(double now_sec, AnimationValue& out_value, bool& out_finished) const {
    bool active = false;
    const double linear_t = compute_progress(now_sec, active, out_finished);
    if (!active || values.empty()) {
        return false;
    }
    if (values.size() == 1) {
        out_value = values.front();
        return true;
    }

    const float t = std::clamp(static_cast<float>(linear_t), 0.0f, 1.0f);
    const std::size_t n = values.size();
    auto key_time_at = [&](std::size_t idx) noexcept -> float {
        if (key_times.size() == n) {
            return key_times[idx];
        }
        return static_cast<float>(idx) / static_cast<float>(n - 1);
    };

    std::size_t seg = n - 2;
    for (std::size_t i = 0; i + 1 < n; ++i) {
        if (t <= key_time_at(i + 1)) {
            seg = i;
            break;
        }
    }

    const float t0 = key_time_at(seg);
    const float t1 = key_time_at(seg + 1);
    const float span = std::max(t1 - t0, 1e-6f);
    const float local_t = std::clamp((t - t0) / span, 0.0f, 1.0f);
    const TimingFunction& tf = (seg < timing_functions.size()) ? timing_functions[seg] : timing_function;
    out_value = lerp_animation_value(values[seg], values[seg + 1], tf.evaluate(local_t));
    return true;
}

std::unique_ptr<CAAnimation> CAKeyframeAnimation::clone() const {
    return std::make_unique<CAKeyframeAnimation>(*this);
}

bool CASpringAnimation::sample(double now_sec, AnimationValue& out_value, bool& out_finished) const {
    bool active = false;
    out_finished = false;
    const double elapsed = now_sec - begin_time;
    if (elapsed < 0.0) {
        if (fill_mode == AnimationFillMode::Backwards || fill_mode == AnimationFillMode::Both) {
            out_value = from_value;
            return true;
        }
        return false;
    }

    const double settle = (duration > 0.0) ? duration : spring.settling_duration();
    if (elapsed >= settle) {
        out_finished = true;
        if (fill_mode == AnimationFillMode::Forwards || fill_mode == AnimationFillMode::Both) {
            out_value = to_value;
            return true;
        }
        return false;
    }

    active = true;
    const double p = spring.evaluate(elapsed);
    out_value = lerp_animation_value(from_value, to_value, static_cast<float>(p));
    return active;
}

std::unique_ptr<CAAnimation> CASpringAnimation::clone() const {
    return std::make_unique<CASpringAnimation>(*this);
}

CAAnimationGroup::CAAnimationGroup(const CAAnimationGroup& other)
    : CAAnimation(other) {
    animations.reserve(other.animations.size());
    for (const auto& anim : other.animations) {
        if (anim) {
            animations.push_back(anim->clone());
        }
    }
}

CAAnimationGroup& CAAnimationGroup::operator=(const CAAnimationGroup& other) {
    if (this != &other) {
        CAAnimation::operator=(other);
        animations.clear();
        animations.reserve(other.animations.size());
        for (const auto& anim : other.animations) {
            if (anim) {
                animations.push_back(anim->clone());
            }
        }
    }
    return *this;
}

bool CAAnimationGroup::sample(double now_sec, AnimationValue& out_value, bool& out_finished) const {
    bool active = false;
    const double p = compute_progress(now_sec, active, out_finished);
    if (!active) {
        return false;
    }
    out_value = timing_function.evaluate(static_cast<float>(p));
    return true;
}

std::unique_ptr<CAAnimation> CAAnimationGroup::clone() const {
    return std::make_unique<CAAnimationGroup>(*this);
}

bool CATransition::sample(double now_sec, AnimationValue& out_value, bool& out_finished) const {
    bool active = false;
    const double linear_t = compute_progress(now_sec, active, out_finished);
    if (!active) {
        return false;
    }
    const float eased = timing_function.evaluate(static_cast<float>(linear_t));
    out_value = start_progress + (end_progress - start_progress) * eased;
    return true;
}

std::unique_ptr<CAAnimation> CATransition::clone() const {
    return std::make_unique<CATransition>(*this);
}

DisplayLink::DisplayLink(double refresh_hz) noexcept
    : refresh_hz_(std::clamp(refresh_hz, 1.0, 480.0)) {
    LARGE_INTEGER freq{};
    if (::QueryPerformanceFrequency(&freq) != FALSE && freq.QuadPart > 0) {
        qpc_freq_ = freq.QuadPart;
    }
}

double DisplayLink::now_sec() const noexcept {
    return current_sec_;
}

double DisplayLink::last_dt_sec() const noexcept {
    return last_dt_sec_;
}

double DisplayLink::refresh_hz() const noexcept {
    return refresh_hz_;
}

std::uint64_t DisplayLink::frame_index() const noexcept {
    return frame_index_;
}

void DisplayLink::set_refresh_hz(double refresh_hz) noexcept {
    refresh_hz_ = std::clamp(refresh_hz, 1.0, 480.0);
}

void DisplayLink::set_use_dwm_flush(bool enabled) noexcept {
    use_dwm_flush_ = enabled;
}

void DisplayLink::reset(double start_sec) noexcept {
    current_sec_ = start_sec;
    last_dt_sec_ = 0.0;
    frame_index_ = 0;
    wall_clock_initialized_ = false;
    qpc_start_ = 0;
}

double DisplayLink::advance(double dt_sec) noexcept {
    const double clamped = std::max(dt_sec, 0.0);
    last_dt_sec_ = clamped;
    current_sec_ += clamped;
    ++frame_index_;
    return current_sec_;
}

double DisplayLink::wait_next_frame() noexcept {
    if (use_dwm_flush_) {
        (void)::DwmFlush();
    }

    LARGE_INTEGER now{};
    if (qpc_freq_ > 0 && ::QueryPerformanceCounter(&now) != FALSE) {
        if (!wall_clock_initialized_) {
            qpc_start_ = now.QuadPart;
            wall_clock_initialized_ = true;
            last_dt_sec_ = 0.0;
            current_sec_ = 0.0;
            ++frame_index_;
            return current_sec_;
        }
        const double elapsed = static_cast<double>(now.QuadPart - qpc_start_) / static_cast<double>(qpc_freq_);
        last_dt_sec_ = std::max(elapsed - current_sec_, 0.0);
        current_sec_ = elapsed;
        ++frame_index_;
        return current_sec_;
    }

    return advance(1.0 / refresh_hz_);
}

} // namespace winxnu::wm
