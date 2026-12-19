// SPDX-License-Identifier: GPL-3.0-or-later
#include "wm/ca_server.h"

#include <algorithm>
#include <utility>

namespace winxnu::wm {

CAContextID CARenderServer::create_context(std::uint32_t owner_pid, CGWindowID window_id) {
    const CAContextID cid = next_context_id_++;
    CAContext ctx;
    ctx.context_id = cid;
    ctx.owner_pid = owner_pid;
    ctx.window_id = window_id;
    contexts_.emplace(cid, std::move(ctx));
    return cid;
}

bool CARenderServer::destroy_context(CAContextID context_id) {
    return contexts_.erase(context_id) > 0;
}

CAContext* CARenderServer::find_context(CAContextID context_id) {
    const auto it = contexts_.find(context_id);
    return (it == contexts_.end()) ? nullptr : &it->second;
}

const CAContext* CARenderServer::find_context(CAContextID context_id) const {
    const auto it = contexts_.find(context_id);
    return (it == contexts_.end()) ? nullptr : &it->second;
}

std::shared_ptr<CALayer> CARenderServer::create_layer(const std::string& name) {
    auto layer = std::make_shared<CALayer>();
    layer->layer_id = next_layer_id_++;
    layer->name = name;
    layer->sync_presentation_from_model();
    layers_.emplace(layer->layer_id, layer);
    return layer;
}

bool CARenderServer::set_root_layer(CAContextID context_id, std::shared_ptr<CALayer> root) {
    auto* ctx = find_context(context_id);
    if (!ctx) {
        return false;
    }
    ctx->root_layer = std::move(root);
    return true;
}

std::shared_ptr<CALayer> CARenderServer::find_layer(CALayerID layer_id) const {
    const auto it = layers_.find(layer_id);
    return (it == layers_.end()) ? nullptr : it->second;
}

bool CARenderServer::add_animation(CALayerID layer_id, std::unique_ptr<CAAnimation> anim) {
    if (!anim) {
        return false;
    }
    const auto layer = find_layer(layer_id);
    if (!layer) {
        return false;
    }

    if (!anim->key.empty()) {
        remove_animation(layer_id, anim->key);
    }

    if (auto* basic = dynamic_cast<CABasicAnimation*>(anim.get())) {
        if (!basic->has_from_value) {
            if (basic->key_path == "opacity") {
                basic->from_value = layer->effective_state().opacity;
            } else if (basic->key_path == "position") {
                basic->from_value = layer->effective_state().position;
            } else if (basic->key_path == "bounds") {
                basic->from_value = layer->effective_state().bounds;
            } else if (basic->key_path == "transform") {
                basic->from_value = layer->effective_state().transform;
            } else if (basic->key_path == "backgroundColor") {
                basic->from_value = layer->effective_state().background_color;
            } else if (basic->key_path == "cornerRadius") {
                basic->from_value = layer->effective_state().corner_radius;
            } else if (basic->key_path == "borderWidth") {
                basic->from_value = layer->effective_state().border_width;
            } else if (basic->key_path == "shadowOpacity") {
                basic->from_value = layer->effective_state().shadow_opacity;
            } else if (basic->key_path == "shadowRadius") {
                basic->from_value = layer->effective_state().shadow_radius;
            }
            basic->has_from_value = true;
        }
    }

    animations_.push_back(ActiveAnimEntry{layer_id, std::move(anim)});
    return true;
}

bool CARenderServer::remove_animation(CALayerID layer_id, const std::string& key) {
    const auto prev_size = animations_.size();
    animations_.erase(
        std::remove_if(
            animations_.begin(),
            animations_.end(),
            [&](const ActiveAnimEntry& e) {
                return e.layer_id == layer_id && e.animation && e.animation->key == key;
            }),
        animations_.end());
    return animations_.size() != prev_size;
}

void CARenderServer::remove_all_animations(CALayerID layer_id) {
    animations_.erase(
        std::remove_if(
            animations_.begin(),
            animations_.end(),
            [&](const ActiveAnimEntry& e) { return e.layer_id == layer_id; }),
        animations_.end());
}

std::size_t CARenderServer::active_animation_count() const noexcept {
    return animations_.size();
}

void CARenderServer::begin_transaction(double duration, bool disable_actions) {
    CATransactionState tx;
    tx.active = true;
    tx.disable_actions = disable_actions;
    tx.animation_duration = std::max(duration, 0.0);
    tx.timing_function = TimingFunction::standard_default();
    transaction_stack_.push_back(tx);
}

void CARenderServer::set_transaction_timing_function(TimingFunction tf) {
    if (!transaction_stack_.empty()) {
        transaction_stack_.back().timing_function = tf;
    }
}

void CARenderServer::commit_transaction() {
    if (!transaction_stack_.empty()) {
        transaction_stack_.pop_back();
    }
}

void CARenderServer::set_layer_opacity(CALayerID layer_id, float opacity, double now_sec) {
    auto layer = find_layer(layer_id);
    if (!layer) {
        return;
    }
    const float from = layer->opacity;
    layer->opacity = opacity;
    if (!transaction_stack_.empty() && !transaction_stack_.back().disable_actions &&
        transaction_stack_.back().animation_duration > 0.0) {
        auto anim = std::make_unique<CABasicAnimation>();
        anim->key = "opacity";
        anim->key_path = "opacity";
        anim->from_value = from;
        anim->has_from_value = true;
        anim->to_value = opacity;
        anim->begin_time = now_sec;
        anim->duration = transaction_stack_.back().animation_duration;
        anim->timing_function = transaction_stack_.back().timing_function;
        (void)add_animation(layer_id, std::move(anim));
    } else {
        layer->presentation.opacity = opacity;
        layer->has_presentation = true;
    }
}

void CARenderServer::set_layer_position(CALayerID layer_id, PointF position, double now_sec) {
    auto layer = find_layer(layer_id);
    if (!layer) {
        return;
    }
    const PointF from = layer->position;
    layer->position = position;
    if (!transaction_stack_.empty() && !transaction_stack_.back().disable_actions &&
        transaction_stack_.back().animation_duration > 0.0) {
        auto anim = std::make_unique<CABasicAnimation>();
        anim->key = "position";
        anim->key_path = "position";
        anim->from_value = from;
        anim->has_from_value = true;
        anim->to_value = position;
        anim->begin_time = now_sec;
        anim->duration = transaction_stack_.back().animation_duration;
        anim->timing_function = transaction_stack_.back().timing_function;
        (void)add_animation(layer_id, std::move(anim));
    } else {
        layer->presentation.position = position;
        layer->has_presentation = true;
    }
}

void CARenderServer::set_layer_bounds(CALayerID layer_id, RectF bounds, double now_sec) {
    auto layer = find_layer(layer_id);
    if (!layer) {
        return;
    }
    const RectF from = layer->bounds;
    layer->bounds = bounds;
    if (!transaction_stack_.empty() && !transaction_stack_.back().disable_actions &&
        transaction_stack_.back().animation_duration > 0.0) {
        auto anim = std::make_unique<CABasicAnimation>();
        anim->key = "bounds";
        anim->key_path = "bounds";
        anim->from_value = from;
        anim->has_from_value = true;
        anim->to_value = bounds;
        anim->begin_time = now_sec;
        anim->duration = transaction_stack_.back().animation_duration;
        anim->timing_function = transaction_stack_.back().timing_function;
        (void)add_animation(layer_id, std::move(anim));
    } else {
        layer->presentation.bounds = bounds;
        layer->has_presentation = true;
    }
}

void CARenderServer::set_layer_transform(CALayerID layer_id, const Transform4x4& transform, double now_sec) {
    auto layer = find_layer(layer_id);
    if (!layer) {
        return;
    }
    const Transform4x4 from = layer->transform;
    layer->transform = transform;
    if (!transaction_stack_.empty() && !transaction_stack_.back().disable_actions &&
        transaction_stack_.back().animation_duration > 0.0) {
        auto anim = std::make_unique<CABasicAnimation>();
        anim->key = "transform";
        anim->key_path = "transform";
        anim->from_value = from;
        anim->has_from_value = true;
        anim->to_value = transform;
        anim->begin_time = now_sec;
        anim->duration = transaction_stack_.back().animation_duration;
        anim->timing_function = transaction_stack_.back().timing_function;
        (void)add_animation(layer_id, std::move(anim));
    } else {
        layer->presentation.transform = transform;
        layer->has_presentation = true;
    }
}

void CARenderServer::set_layer_background_color(CALayerID layer_id, ColorF color, double now_sec) {
    auto layer = find_layer(layer_id);
    if (!layer) {
        return;
    }
    const ColorF from = layer->background_color;
    layer->background_color = color;
    if (!transaction_stack_.empty() && !transaction_stack_.back().disable_actions &&
        transaction_stack_.back().animation_duration > 0.0) {
        auto anim = std::make_unique<CABasicAnimation>();
        anim->key = "backgroundColor";
        anim->key_path = "backgroundColor";
        anim->from_value = from;
        anim->has_from_value = true;
        anim->to_value = color;
        anim->begin_time = now_sec;
        anim->duration = transaction_stack_.back().animation_duration;
        anim->timing_function = transaction_stack_.back().timing_function;
        (void)add_animation(layer_id, std::move(anim));
    } else {
        layer->presentation.background_color = color;
        layer->has_presentation = true;
    }
}

void CARenderServer::set_layer_corner_radius(CALayerID layer_id, float radius, double now_sec) {
    auto layer = find_layer(layer_id);
    if (!layer) {
        return;
    }
    const float from = layer->corner_radius;
    layer->corner_radius = radius;
    if (!transaction_stack_.empty() && !transaction_stack_.back().disable_actions &&
        transaction_stack_.back().animation_duration > 0.0) {
        auto anim = std::make_unique<CABasicAnimation>();
        anim->key = "cornerRadius";
        anim->key_path = "cornerRadius";
        anim->from_value = from;
        anim->has_from_value = true;
        anim->to_value = radius;
        anim->begin_time = now_sec;
        anim->duration = transaction_stack_.back().animation_duration;
        anim->timing_function = transaction_stack_.back().timing_function;
        (void)add_animation(layer_id, std::move(anim));
    } else {
        layer->presentation.corner_radius = radius;
        layer->has_presentation = true;
    }
}

void CARenderServer::apply_animated_value(CALayer& layer, const std::string& key_path, const AnimationValue& value) {
    if (key_path == "opacity" && std::holds_alternative<float>(value)) {
        layer.presentation.opacity = std::clamp(std::get<float>(value), 0.0f, 1.0f);
    } else if (key_path == "position" && std::holds_alternative<PointF>(value)) {
        layer.presentation.position = std::get<PointF>(value);
    } else if (key_path == "bounds" && std::holds_alternative<RectF>(value)) {
        layer.presentation.bounds = std::get<RectF>(value);
    } else if (key_path == "transform" && std::holds_alternative<Transform4x4>(value)) {
        layer.presentation.transform = std::get<Transform4x4>(value);
    } else if (key_path == "backgroundColor" && std::holds_alternative<ColorF>(value)) {
        layer.presentation.background_color = std::get<ColorF>(value);
    } else if (key_path == "cornerRadius" && std::holds_alternative<float>(value)) {
        layer.presentation.corner_radius = std::max(std::get<float>(value), 0.0f);
    } else if (key_path == "borderWidth" && std::holds_alternative<float>(value)) {
        layer.presentation.border_width = std::max(std::get<float>(value), 0.0f);
    } else if (key_path == "borderColor" && std::holds_alternative<ColorF>(value)) {
        layer.presentation.border_color = std::get<ColorF>(value);
    } else if (key_path == "shadowOpacity" && std::holds_alternative<float>(value)) {
        layer.presentation.shadow_opacity = std::clamp(std::get<float>(value), 0.0f, 1.0f);
    } else if (key_path == "shadowRadius" && std::holds_alternative<float>(value)) {
        layer.presentation.shadow_radius = std::max(std::get<float>(value), 0.0f);
    }
    layer.has_presentation = true;
}

void CARenderServer::apply_single_animation(CALayer& layer, const CAAnimation& anim, double now_sec, bool& out_finished) {
    if (const auto* group = dynamic_cast<const CAAnimationGroup*>(&anim)) {
        bool all_done = true;
        for (const auto& child : group->animations) {
            if (!child) {
                continue;
            }
            bool child_done = false;
            apply_single_animation(layer, *child, now_sec, child_done);
            if (!child_done) {
                all_done = false;
            }
        }
        bool grp_active = false;
        bool grp_done = false;
        (void)group->compute_progress(now_sec, grp_active, grp_done);
        out_finished = all_done && grp_done;
        return;
    }

    AnimationValue sampled{};
    if (anim.sample(now_sec, sampled, out_finished)) {
        if (const auto* transition = dynamic_cast<const CATransition*>(&anim)) {
            if (std::holds_alternative<float>(sampled)) {
                const float p = std::clamp(std::get<float>(sampled), 0.0f, 1.0f);
                if (transition->type == CATransitionType::Fade) {
                    layer.presentation.opacity = p;
                } else {
                    const float w = std::max(layer.bounds.w, 1.0f);
                    const float h = std::max(layer.bounds.h, 1.0f);
                    float dx = 0.0f;
                    float dy = 0.0f;
                    const float inv = 1.0f - p;
                    switch (transition->subtype) {
                        case CATransitionSubtype::FromLeft:   dx = -w * inv; break;
                        case CATransitionSubtype::FromRight:  dx = w * inv; break;
                        case CATransitionSubtype::FromTop:    dy = -h * inv; break;
                        case CATransitionSubtype::FromBottom: dy = h * inv; break;
                    }
                    layer.presentation.transform = Transform4x4::translate(dx, dy);
                }
                layer.has_presentation = true;
            }
        } else {
            apply_animated_value(layer, anim.key_path, sampled);
        }
    }
}

std::size_t CARenderServer::step_animations(double now_sec) {
    for (auto& [id, layer] : layers_) {
        (void)id;
        if (layer) {
            layer->sync_presentation_from_model();
        }
    }

    std::vector<ActiveAnimEntry> survivors;
    survivors.reserve(animations_.size());

    for (auto& entry : animations_) {
        if (!entry.animation) {
            continue;
        }
        auto layer = find_layer(entry.layer_id);
        if (!layer) {
            continue;
        }
        bool finished = false;
        apply_single_animation(*layer, *entry.animation, now_sec, finished);
        if (!finished || !entry.animation->removed_on_completion) {
            survivors.push_back(std::move(entry));
        }
    }

    animations_ = std::move(survivors);
    return animations_.size();
}

} // namespace winxnu::wm
