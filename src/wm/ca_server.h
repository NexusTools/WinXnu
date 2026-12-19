// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "wm/animation.h"
#include "wm/wm_protocol.h"

namespace winxnu::wm {

struct CALayer {
    CALayerID layer_id = kInvalidLayerId;
    CALayerID superlayer_id = kInvalidLayerId;
    std::string name;

    RectF bounds{};
    PointF position{};
    PointF anchor_point{0.5f, 0.5f};
    Transform4x4 transform = Transform4x4::identity();
    float opacity = 1.0f;
    float corner_radius = 0.0f;
    ColorF background_color = ColorF::rgba(0, 0, 0, 0);
    float border_width = 0.0f;
    ColorF border_color = ColorF::rgba(0, 0, 0, 0);
    float shadow_opacity = 0.0f;
    float shadow_radius = 0.0f;
    PointF shadow_offset{0.0f, 0.0f};
    ColorF shadow_color = ColorF::rgba(0, 0, 0, 255);
    bool masks_to_bounds = false;
    bool hidden = false;

    // Optional BGRA premultiplied pixel buffer (IOSurface backing).
    std::vector<std::uint8_t> iosurface_bgra;
    std::uint32_t iosurface_width = 0;
    std::uint32_t iosurface_height = 0;
    std::uint32_t iosurface_stride = 0;

    std::vector<std::shared_ptr<CALayer>> sublayers;

    // Presentation-layer snapshot evaluated by CARenderServer::step_animations().
    struct PresentationState {
        RectF bounds{};
        PointF position{};
        Transform4x4 transform = Transform4x4::identity();
        float opacity = 1.0f;
        float corner_radius = 0.0f;
        ColorF background_color = ColorF::rgba(0, 0, 0, 0);
        float border_width = 0.0f;
        ColorF border_color = ColorF::rgba(0, 0, 0, 0);
        float shadow_opacity = 0.0f;
        float shadow_radius = 0.0f;
    };

    PresentationState presentation{};
    bool has_presentation = false;

    void sync_presentation_from_model() noexcept {
        presentation.bounds = bounds;
        presentation.position = position;
        presentation.transform = transform;
        presentation.opacity = opacity;
        presentation.corner_radius = corner_radius;
        presentation.background_color = background_color;
        presentation.border_width = border_width;
        presentation.border_color = border_color;
        presentation.shadow_opacity = shadow_opacity;
        presentation.shadow_radius = shadow_radius;
        has_presentation = true;
    }

    [[nodiscard]] const PresentationState& effective_state() const noexcept {
        return has_presentation ? presentation : default_presentation();
    }

    void add_sublayer(std::shared_ptr<CALayer> child) {
        if (!child) {
            return;
        }
        child->superlayer_id = layer_id;
        sublayers.push_back(std::move(child));
    }

private:
    mutable PresentationState fallback_{};
    [[nodiscard]] const PresentationState& default_presentation() const noexcept {
        fallback_.bounds = bounds;
        fallback_.position = position;
        fallback_.transform = transform;
        fallback_.opacity = opacity;
        fallback_.corner_radius = corner_radius;
        fallback_.background_color = background_color;
        fallback_.border_width = border_width;
        fallback_.border_color = border_color;
        fallback_.shadow_opacity = shadow_opacity;
        fallback_.shadow_radius = shadow_radius;
        return fallback_;
    }
};

struct CAContext {
    CAContextID context_id = 0;
    std::uint32_t owner_pid = 0;
    CGWindowID window_id = kInvalidWindowId;
    std::shared_ptr<CALayer> root_layer;
};

struct CATransactionState {
    bool active = false;
    bool disable_actions = false;
    double animation_duration = 0.25;
    TimingFunction timing_function = TimingFunction::standard_default();
};

class CARenderServer {
public:
    CARenderServer() = default;

    [[nodiscard]] CAContextID create_context(std::uint32_t owner_pid, CGWindowID window_id = kInvalidWindowId);
    bool destroy_context(CAContextID context_id);
    [[nodiscard]] CAContext* find_context(CAContextID context_id);
    [[nodiscard]] const CAContext* find_context(CAContextID context_id) const;

    [[nodiscard]] std::shared_ptr<CALayer> create_layer(const std::string& name = {});
    bool set_root_layer(CAContextID context_id, std::shared_ptr<CALayer> root);
    [[nodiscard]] std::shared_ptr<CALayer> find_layer(CALayerID layer_id) const;

    // Explicit CoreAnimation registration
    bool add_animation(CALayerID layer_id, std::unique_ptr<CAAnimation> anim);
    bool remove_animation(CALayerID layer_id, const std::string& key);
    void remove_all_animations(CALayerID layer_id);
    [[nodiscard]] std::size_t active_animation_count() const noexcept;

    // CATransaction implicit animation support
    void begin_transaction(double duration = 0.25, bool disable_actions = false);
    void set_transaction_timing_function(TimingFunction tf);
    void commit_transaction();

    // Animated property setters (emit implicit CABasicAnimation inside an active transaction)
    void set_layer_opacity(CALayerID layer_id, float opacity, double now_sec = 0.0);
    void set_layer_position(CALayerID layer_id, PointF position, double now_sec = 0.0);
    void set_layer_bounds(CALayerID layer_id, RectF bounds, double now_sec = 0.0);
    void set_layer_transform(CALayerID layer_id, const Transform4x4& transform, double now_sec = 0.0);
    void set_layer_background_color(CALayerID layer_id, ColorF color, double now_sec = 0.0);
    void set_layer_corner_radius(CALayerID layer_id, float radius, double now_sec = 0.0);

    // Evaluates all active animations at `now_sec` into presentation-layer values.
    // Returns the number of animations still active after stepping.
    std::size_t step_animations(double now_sec);

private:
    struct ActiveAnimEntry {
        CALayerID layer_id = kInvalidLayerId;
        std::unique_ptr<CAAnimation> animation;
    };

    void apply_animated_value(CALayer& layer, const std::string& key_path, const AnimationValue& value);
    void apply_single_animation(CALayer& layer, const CAAnimation& anim, double now_sec, bool& out_finished);

    CAContextID next_context_id_ = 1;
    CALayerID next_layer_id_ = 1;
    std::unordered_map<CAContextID, CAContext> contexts_;
    std::unordered_map<CALayerID, std::shared_ptr<CALayer>> layers_;
    std::vector<ActiveAnimEntry> animations_;
    std::vector<CATransactionState> transaction_stack_;
};

} // namespace winxnu::wm
