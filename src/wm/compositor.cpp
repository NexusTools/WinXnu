// SPDX-License-Identifier: GPL-3.0-or-later
#include "wm/compositor.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <mutex>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>

namespace winxnu::wm {

namespace {

class GdiplusRuntime {
public:
    GdiplusRuntime() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (refcount_ == 0) {
            Gdiplus::GdiplusStartupInput input;
            if (Gdiplus::GdiplusStartup(&token_, &input, nullptr) == Gdiplus::Ok) {
                active_ = true;
            }
        }
        ++refcount_;
    }

    ~GdiplusRuntime() = default;

    [[nodiscard]] bool ok() const noexcept { return active_; }

private:
    static inline std::mutex mutex_{};
    static inline ULONG_PTR token_ = 0;
    static inline std::size_t refcount_ = 0;
    static inline bool active_ = false;
};

[[nodiscard]] Gdiplus::Color to_gp_color(const ColorF& c, float opacity_mul = 1.0f) noexcept {
    const float a = std::clamp(c.a * opacity_mul, 0.0f, 1.0f);
    return Gdiplus::Color(
        static_cast<BYTE>(a * 255.0f + 0.5f),
        c.r8(),
        c.g8(),
        c.b8());
}

void build_rounded_rect_path(Gdiplus::GraphicsPath& path, const Gdiplus::RectF& rect, float radius) {
    path.Reset();
    const float max_r = std::min(rect.Width, rect.Height) * 0.5f;
    const float r = std::clamp(radius, 0.0f, max_r);
    if (r <= 0.1f) {
        path.AddRectangle(rect);
        return;
    }

    const float d = r * 2.0f;
    path.AddArc(rect.X, rect.Y, d, d, 180.0f, 90.0f);
    path.AddArc(rect.X + rect.Width - d, rect.Y, d, d, 270.0f, 90.0f);
    path.AddArc(rect.X + rect.Width - d, rect.Y + rect.Height - d, d, d, 0.0f, 90.0f);
    path.AddArc(rect.X, rect.Y + rect.Height - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

void build_top_rounded_rect_path(Gdiplus::GraphicsPath& path, const Gdiplus::RectF& rect, float radius) {
    path.Reset();
    const float max_r = std::min(rect.Width * 0.5f, rect.Height);
    const float r = std::clamp(radius, 0.0f, max_r);
    if (r <= 0.1f) {
        path.AddRectangle(rect);
        return;
    }
    const float d = r * 2.0f;
    path.AddArc(rect.X, rect.Y, d, d, 180.0f, 90.0f);
    path.AddArc(rect.X + rect.Width - d, rect.Y, d, d, 270.0f, 90.0f);
    path.AddLine(rect.X + rect.Width, rect.Y + rect.Height, rect.X, rect.Y + rect.Height);
    path.CloseFigure();
}

void draw_traffic_light_glyph(
    Gdiplus::Graphics& g,
    TrafficLightHover kind,
    float cx,
    float cy,
    float radius) {
    Gdiplus::Pen pen(Gdiplus::Color(220, 42, 20, 12), 1.35f);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);

    const float s = radius * 0.48f;
    if (kind == TrafficLightHover::Close) {
        pen.SetColor(Gdiplus::Color(225, 76, 0, 0));
        g.DrawLine(&pen, cx - s, cy - s, cx + s, cy + s);
        g.DrawLine(&pen, cx + s, cy - s, cx - s, cy + s);
    } else if (kind == TrafficLightHover::Minimize) {
        pen.SetColor(Gdiplus::Color(225, 112, 66, 0));
        g.DrawLine(&pen, cx - s * 1.1f, cy, cx + s * 1.1f, cy);
    } else if (kind == TrafficLightHover::Zoom) {
        pen.SetColor(Gdiplus::Color(225, 0, 82, 0));
        g.DrawLine(&pen, cx - s * 0.9f, cy, cx + s * 0.9f, cy);
        g.DrawLine(&pen, cx, cy - s * 0.9f, cx, cy + s * 0.9f);
    }
}

void draw_traffic_lights(
    Gdiplus::Graphics& g,
    float window_width,
    const MacWindowChromeState& chrome) {
    const TrafficLightRects rects = traffic_light_rects(window_width, chrome.titlebar_height);
    const bool show_glyphs = (chrome.hover != TrafficLightHover::None);

    const bool dark = (chrome.appearance == WindowAppearance::AquaDark);
    const Gdiplus::Color muted_fill = dark ? Gdiplus::Color(255, 0x4A, 0x4A, 0x4C)
                                           : Gdiplus::Color(255, 0xDC, 0xDC, 0xDC);
    const Gdiplus::Color muted_border = dark ? Gdiplus::Color(180, 0x35, 0x35, 0x37)
                                             : Gdiplus::Color(180, 0xB8, 0xB8, 0xB8);

    struct LightSpec {
        RectF r;
        TrafficLightHover kind;
        Gdiplus::Color fill;
        Gdiplus::Color border;
    };

    const LightSpec lights[3] = {
        {rects.close, TrafficLightHover::Close,
         Gdiplus::Color(255, 0xFF, 0x5F, 0x57), Gdiplus::Color(180, 0xE0, 0x44, 0x3E)},
        {rects.minimize, TrafficLightHover::Minimize,
         Gdiplus::Color(255, 0xFE, 0xBC, 0x2E), Gdiplus::Color(180, 0xDE, 0xA1, 0x23)},
        {rects.zoom, TrafficLightHover::Zoom,
         Gdiplus::Color(255, 0x28, 0xC8, 0x40), Gdiplus::Color(180, 0x1A, 0xAB, 0x29)},
    };

    for (const auto& light : lights) {
        const Gdiplus::RectF el(light.r.x, light.r.y, light.r.w, light.r.h);
        const bool lit = chrome.active || (chrome.hover != TrafficLightHover::None);
        Gdiplus::SolidBrush fill(lit ? light.fill : muted_fill);
        Gdiplus::Pen border(lit ? light.border : muted_border, 0.75f);
        g.FillEllipse(&fill, el);
        g.DrawEllipse(&border, el);

        if (show_glyphs) {
            const float cx = light.r.x + light.r.w * 0.5f;
            const float cy = light.r.y + light.r.h * 0.5f;
            draw_traffic_light_glyph(g, light.kind, cx, cy, light.r.w * 0.5f);
        }
    }
}

void draw_titlebar(
    Gdiplus::Graphics& g,
    int width,
    const MacWindowChromeState& chrome) {
    if (chrome.chrome_style == WindowChromeStyle::MacBorderless) {
        return;
    }

    const bool dark = (chrome.appearance == WindowAppearance::AquaDark);
    const Gdiplus::RectF bar_rect(0.0f, 0.0f, static_cast<float>(width), chrome.titlebar_height);

    Gdiplus::GraphicsPath bar_path;
    build_top_rounded_rect_path(bar_path, bar_rect, chrome.corner_radius);

    // Frosted vibrancy / glass gradient titlebar
    const Gdiplus::Color top_col = dark
        ? (chrome.active ? Gdiplus::Color(255, 58, 58, 62) : Gdiplus::Color(255, 44, 44, 46))
        : (chrome.active ? Gdiplus::Color(255, 246, 246, 248) : Gdiplus::Color(255, 232, 232, 234));
    const Gdiplus::Color bot_col = dark
        ? (chrome.active ? Gdiplus::Color(255, 44, 44, 47) : Gdiplus::Color(255, 38, 38, 40))
        : (chrome.active ? Gdiplus::Color(255, 230, 230, 234) : Gdiplus::Color(255, 222, 222, 225));

    Gdiplus::LinearGradientBrush grad(bar_rect, top_col, bot_col, Gdiplus::LinearGradientModeVertical);
    g.FillPath(&grad, &bar_path);

    // Top specular hairline highlight
    Gdiplus::Pen specular(
        dark ? Gdiplus::Color(70, 255, 255, 255) : Gdiplus::Color(200, 255, 255, 255),
        1.0f);
    g.DrawLine(
        &specular,
        chrome.corner_radius,
        0.75f,
        static_cast<float>(width) - chrome.corner_radius,
        0.75f);

    // Subtle bottom divider
    Gdiplus::Pen divider(
        dark ? Gdiplus::Color(160, 18, 18, 20) : Gdiplus::Color(110, 0, 0, 0),
        1.0f);
    g.DrawLine(&divider, 0.0f, chrome.titlebar_height - 0.5f, static_cast<float>(width), chrome.titlebar_height - 0.5f);

    if (chrome.chrome_style == WindowChromeStyle::MacAuthentic) {
        draw_traffic_lights(g, static_cast<float>(width), chrome);
    }

    // Centered Semibold title
    if (!chrome.title.empty()) {
        Gdiplus::FontFamily family(L"Segoe UI");
        Gdiplus::Font font(&family, 13.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::StringFormat fmt;
        fmt.SetAlignment(Gdiplus::StringAlignmentCenter);
        fmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        fmt.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
        fmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);

        const Gdiplus::Color text_col = dark
            ? (chrome.active ? Gdiplus::Color(240, 240, 242, 245) : Gdiplus::Color(150, 190, 190, 195))
            : (chrome.active ? Gdiplus::Color(235, 28, 28, 30) : Gdiplus::Color(145, 90, 90, 95));
        Gdiplus::SolidBrush text_brush(text_col);

        const float pad = 80.0f;
        const Gdiplus::RectF title_rect(
            pad,
            0.0f,
            std::max(0.0f, static_cast<float>(width) - pad * 2.0f),
            chrome.titlebar_height);
        g.DrawString(chrome.title.c_str(), -1, &font, title_rect, &fmt, &text_brush);
    }
}

void render_layer_recursive(
    Gdiplus::Graphics& g,
    const std::shared_ptr<CALayer>& layer,
    float parent_opacity) {
    if (!layer || layer->hidden) {
        return;
    }

    const auto& s = layer->effective_state();
    const float eff_opacity = std::clamp(parent_opacity * s.opacity, 0.0f, 1.0f);
    if (eff_opacity <= 0.001f) {
        return;
    }

    const Gdiplus::GraphicsState saved = g.Save();

    // Compute local origin from position, bounds, and anchor_point
    const float ox = s.position.x - s.bounds.w * layer->anchor_point.x;
    const float oy = s.position.y - s.bounds.h * layer->anchor_point.y;
    const float ax = s.bounds.w * layer->anchor_point.x;
    const float ay = s.bounds.h * layer->anchor_point.y;

    g.TranslateTransform(ox + ax + s.transform.tx(), oy + ay + s.transform.ty());
    const float m00 = s.transform.m[0];
    const float m01 = s.transform.m[1];
    const float m10 = s.transform.m[4];
    const float m11 = s.transform.m[5];
    Gdiplus::Matrix xform(m00, m01, m10, m11, 0.0f, 0.0f);
    g.MultiplyTransform(&xform);
    g.TranslateTransform(-ax, -ay);

    const Gdiplus::RectF local_rect(0.0f, 0.0f, s.bounds.w, s.bounds.h);

    // Layer drop shadow (simple soft multi-ring approximation)
    if (s.shadow_opacity > 0.01f && s.shadow_radius > 0.1f) {
        const int rings = 3;
        for (int i = rings; i >= 1; --i) {
            const float spread = s.shadow_radius * (static_cast<float>(i) / static_cast<float>(rings));
            const Gdiplus::RectF sr(
                local_rect.X + layer->shadow_offset.x - spread,
                local_rect.Y + layer->shadow_offset.y - spread,
                local_rect.Width + spread * 2.0f,
                local_rect.Height + spread * 2.0f);
            Gdiplus::GraphicsPath sp;
            build_rounded_rect_path(sp, sr, s.corner_radius + spread * 0.5f);
            const float alpha = (s.shadow_opacity * eff_opacity) / static_cast<float>(rings * 2);
            Gdiplus::SolidBrush sb(to_gp_color(layer->shadow_color, alpha));
            g.FillPath(&sb, &sp);
        }
    }

    Gdiplus::GraphicsPath layer_path;
    build_rounded_rect_path(layer_path, local_rect, s.corner_radius);

    if (layer->masks_to_bounds || s.corner_radius > 0.1f) {
        g.SetClip(&layer_path, Gdiplus::CombineModeIntersect);
    }

    // Background fill
    if (s.background_color.a > 0.001f) {
        Gdiplus::SolidBrush bg(to_gp_color(s.background_color, eff_opacity));
        g.FillPath(&bg, &layer_path);
    }

    // IOSurface BGRA blit
    if (!layer->iosurface_bgra.empty() &&
        layer->iosurface_width > 0 &&
        layer->iosurface_height > 0 &&
        layer->iosurface_stride >= layer->iosurface_width * 4) {
        Gdiplus::Bitmap bmp(
            static_cast<INT>(layer->iosurface_width),
            static_cast<INT>(layer->iosurface_height),
            static_cast<INT>(layer->iosurface_stride),
            PixelFormat32bppPARGB,
            const_cast<BYTE*>(layer->iosurface_bgra.data()));
        g.DrawImage(&bmp, local_rect);
    }

    // Border stroke
    if (s.border_width > 0.05f && s.border_color.a > 0.001f) {
        Gdiplus::Pen border(to_gp_color(s.border_color, eff_opacity), s.border_width);
        g.DrawPath(&border, &layer_path);
    }

    // Recurse into sublayers
    for (const auto& child : layer->sublayers) {
        render_layer_recursive(g, child, eff_opacity);
    }

    g.Restore(saved);
}

void render_window_scene(
    Gdiplus::Graphics& g,
    int width,
    int height,
    const MacWindowChromeState& chrome,
    const std::shared_ptr<CALayer>& root_layer) {
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);

    const bool dark = (chrome.appearance == WindowAppearance::AquaDark);
    const Gdiplus::RectF win_rect(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height));

    // Clear outer corner pixels transparently when rendering to DIB
    g.Clear(Gdiplus::Color(0, 0, 0, 0));

    Gdiplus::GraphicsPath frame_path;
    build_rounded_rect_path(frame_path, win_rect, chrome.corner_radius);

    const Gdiplus::GraphicsState clip_state = g.Save();
    g.SetClip(&frame_path, Gdiplus::CombineModeReplace);

    // Window body background
    const Gdiplus::Color body_col = dark
        ? Gdiplus::Color(255, 30, 30, 32)
        : Gdiplus::Color(255, 245, 245, 247);
    Gdiplus::SolidBrush body_brush(body_col);
    g.FillPath(&body_brush, &frame_path);

    // Render CoreAnimation layer tree inside content area (or full window if borderless)
    if (root_layer) {
        const Gdiplus::GraphicsState content_state = g.Save();
        const float top_offset = (chrome.chrome_style == WindowChromeStyle::MacBorderless)
            ? 0.0f
            : chrome.titlebar_height;
        g.TranslateTransform(0.0f, top_offset);
        render_layer_recursive(g, root_layer, 1.0f);
        g.Restore(content_state);
    }

    // Draw macOS titlebar and traffic lights over the top chrome region
    draw_titlebar(g, width, chrome);

    g.Restore(clip_state);

    // Crisp outer window border hairline
    const Gdiplus::Color border_col = dark
        ? Gdiplus::Color(160, 120, 120, 128)
        : Gdiplus::Color(70, 0, 0, 0);
    Gdiplus::Pen border_pen(border_col, 1.0f);
    const Gdiplus::RectF inset_rect(0.5f, 0.5f, static_cast<float>(width) - 1.0f, static_cast<float>(height) - 1.0f);
    Gdiplus::GraphicsPath border_path;
    build_rounded_rect_path(border_path, inset_rect, chrome.corner_radius);
    g.DrawPath(&border_pen, &border_path);
}

} // namespace

TrafficLightRects traffic_light_rects(float window_width, float titlebar_height) noexcept {
    constexpr float kDiameter = 12.0f;
    constexpr float kGap = 8.0f;
    constexpr float kLeft = 14.0f;
    const float y = (titlebar_height - kDiameter) * 0.5f;

    TrafficLightRects out;
    out.close = RectF{kLeft, y, kDiameter, kDiameter};
    out.minimize = RectF{kLeft + (kDiameter + kGap), y, kDiameter, kDiameter};
    out.zoom = RectF{kLeft + 2.0f * (kDiameter + kGap), y, kDiameter, kDiameter};
    out.group = RectF{
        kLeft - 4.0f,
        y - 4.0f,
        std::min(window_width, 3.0f * kDiameter + 2.0f * kGap + 8.0f),
        kDiameter + 8.0f,
    };
    return out;
}

bool render_mac_window_to_dc(
    HDC hdc,
    int width,
    int height,
    const MacWindowChromeState& chrome,
    const std::shared_ptr<CALayer>& root_layer) {
    if (!hdc || width <= 0 || height <= 0) {
        return false;
    }
    GdiplusRuntime rt;
    if (!rt.ok()) {
        return false;
    }
    Gdiplus::Graphics g(hdc);
    render_window_scene(g, width, height, chrome, root_layer);
    return g.GetLastStatus() == Gdiplus::Ok;
}

bool render_mac_window_to_bmp(
    const std::string& path,
    int width,
    int height,
    const MacWindowChromeState& chrome,
    const std::shared_ptr<CALayer>& root_layer) {
    if (path.empty() || width <= 0 || height <= 0) {
        return false;
    }
    GdiplusRuntime rt;
    if (!rt.ok()) {
        return false;
    }

    const int stride = width * 4;
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(stride) * static_cast<std::size_t>(height), 0);

    {
        Gdiplus::Bitmap bmp(width, height, stride, PixelFormat32bppPARGB, pixels.data());
        Gdiplus::Graphics g(&bmp);
        render_window_scene(g, width, height, chrome, root_layer);
    }

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }

    const std::uint32_t image_size = static_cast<std::uint32_t>(pixels.size());
    const std::uint32_t file_size = 14u + 40u + image_size;

    BITMAPFILEHEADER bfh{};
    bfh.bfType = 0x4D42; // 'BM'
    bfh.bfSize = file_size;
    bfh.bfOffBits = 14u + 40u;

    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = width;
    bih.biHeight = -height; // top-down DIB
    bih.biPlanes = 1;
    bih.biBitCount = 32;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = image_size;

    out.write(reinterpret_cast<const char*>(&bfh), sizeof(bfh));
    out.write(reinterpret_cast<const char*>(&bih), sizeof(bih));
    out.write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
    return out.good();
}

} // namespace winxnu::wm
