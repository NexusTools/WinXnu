// SPDX-License-Identifier: GPL-3.0-or-later
#include "test_harness.h"

#include "wm/animation.h"
#include "wm/app_identity.h"
#include "wm/ca_server.h"
#include "wm/compositor.h"
#include "wm/display_mgr.h"
#include "wm/input_bridge.h"
#include "wm/menubar_popup.h"
#include "wm/menubar_win32.h"
#include "wm/skylight_mig.h"
#include "wm/window_table.h"
#include "wm/wm_protocol.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace winxnu::wm;

fs::path screenshot_dir() {
    char* env_buf = nullptr;
    std::size_t env_len = 0;
    if (_dupenv_s(&env_buf, &env_len, "WINXNU_SCREENSHOT_DIR") == 0 && env_buf != nullptr && env_len > 1) {
        fs::path p(env_buf);
        std::free(env_buf);
        fs::create_directories(p);
        return p;
    }
    if (env_buf != nullptr) {
        std::free(env_buf);
    }
    fs::path p = fs::temp_directory_path() / "winxnu_wm_screenshots";
    fs::create_directories(p);
    return p;
}

std::vector<std::uint8_t> read_file_bytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in.is_open()) {
        return {};
    }
    const auto sz = in.tellg();
    if (sz <= 0) {
        return {};
    }
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(sz));
    in.seekg(0, std::ios::beg);
    in.read(reinterpret_cast<char*>(buf.data()), sz);
    return buf;
}

bool is_non_blank_bmp(const fs::path& path) {
    const auto bytes = read_file_bytes(path);
    if (bytes.size() < 54) {
        return false;
    }
    if (bytes[0] != 'B' || bytes[1] != 'M') {
        return false;
    }
    // Check that pixel data contains variance (not a single flat color).
    const std::size_t offset = 54;
    if (bytes.size() <= offset + 16) {
        return false;
    }
    const std::uint8_t b0 = bytes[offset];
    const std::uint8_t g0 = bytes[offset + 1];
    const std::uint8_t r0 = bytes[offset + 2];
    for (std::size_t i = offset + 4; i + 3 < bytes.size(); i += 64) {
        if (bytes[i] != b0 || bytes[i + 1] != g0 || bytes[i + 2] != r0) {
            return true;
        }
    }
    return false;
}

std::shared_ptr<CALayer> build_finder_demo_tree(CARenderServer& server, bool dark) {
    auto root = server.create_layer("root");
    root->bounds = RectF{0.0f, 0.0f, 720.0f, 440.0f};
    root->background_color = dark ? ColorF::rgba(28, 28, 32, 255) : ColorF::rgba(246, 246, 248, 255);

    auto sidebar = server.create_layer("sidebar");
    sidebar->bounds = RectF{0.0f, 0.0f, 180.0f, 402.0f};
    sidebar->position = PointF{90.0f, 201.0f};
    sidebar->background_color = dark ? ColorF::rgba(38, 38, 44, 245) : ColorF::rgba(232, 234, 240, 245);
    sidebar->border_width = 1.0f;
    sidebar->border_color = dark ? ColorF::rgba(255, 255, 255, 32) : ColorF::rgba(0, 0, 0, 20);
    root->add_sublayer(sidebar);

    auto sel = server.create_layer("selection_pill");
    sel->bounds = RectF{0.0f, 0.0f, 156.0f, 26.0f};
    sel->position = PointF{90.0f, 44.0f};
    sel->corner_radius = 6.0f;
    sel->background_color = ColorF::rgba(0, 122, 255, dark ? 190 : 42);
    sidebar->add_sublayer(sel);

    const ColorF card_colors[3] = {
        ColorF::rgba(0, 122, 255, 220),
        ColorF::rgba(52, 199, 89, 220),
        ColorF::rgba(255, 149, 0, 220),
    };
    for (int i = 0; i < 3; ++i) {
        auto card = server.create_layer("icon_" + std::to_string(i));
        card->bounds = RectF{0.0f, 0.0f, 96.0f, 76.0f};
        card->position = PointF{280.0f + static_cast<float>(i) * 140.0f, 120.0f};
        card->corner_radius = 10.0f;
        card->background_color = card_colors[i];
        root->add_sublayer(card);
    }

    return root;
}

} // namespace

WINXNU_TEST(window_table_z_order_and_focus) {
    WindowTable table;
    const auto w1 = table.create_window(100, L"Finder", RectF{40, 40, 640, 480});
    const auto w2 = table.create_window(101, L"Terminal", RectF{120, 80, 640, 480});
    REQUIRE(w1 != kInvalidWindowId);
    REQUIRE(w2 != kInvalidWindowId);
    CHECK_EQ(table.size(), std::size_t{2});

    CHECK(table.order_front(w1));
    CHECK(table.focus_window(w1));
    CHECK_EQ(table.focused_window(), w1);

    const auto sorted = table.list_windows_sorted();
    REQUIRE_EQ(sorted.size(), std::size_t{2});
    // Back-to-front or front-to-back: ensure w1 has higher z_order than w2.
    const auto r1 = table.get_window(w1);
    const auto r2 = table.get_window(w2);
    REQUIRE(r1.has_value());
    REQUIRE(r2.has_value());
    CHECK(r1->z_order > r2->z_order);

    // Hit test overlapping point should return frontmost window w1.
    CHECK_EQ(table.hit_test(150.0f, 150.0f), w1);
    CHECK(table.destroy_window(w1));
    CHECK_EQ(table.size(), std::size_t{1});
}

WINXNU_TEST(display_mgr_enumerates_primary) {
    DisplayMgr mgr;
    REQUIRE(mgr.refresh());
    CHECK(!mgr.displays().empty());
    const auto primary = mgr.primary_display();
    CHECK(primary.is_primary);
    CHECK(primary.bounds.w > 0.0f);
    CHECK(primary.bounds.h > 0.0f);
}

WINXNU_TEST(skylight_mig_event_roundtrip) {
    WindowTable table;
    SkylightMigServer mig(table);
    const auto wid = mig.create_window(42, L"Notes", RectF{10, 10, 500, 400});
    REQUIRE(wid != kInvalidWindowId);

    SLSEventRecord ev{};
    ev.kind = SLSEventKind::MouseDown;
    ev.window_id = wid;
    ev.x = 123.5f;
    ev.y = 45.25f;
    ev.flags = CGEventFlags::Command;
    mig.post_event(ev);

    CHECK_EQ(mig.pending_event_count(), std::size_t{1});
    SLSEventRecord out{};
    REQUIRE(mig.poll_event(out));
    CHECK_EQ(static_cast<std::uint32_t>(out.kind), static_cast<std::uint32_t>(SLSEventKind::MouseDown));
    CHECK_EQ(out.window_id, wid);
    CHECK_EQ(out.flags, CGEventFlags::Command);
    CHECK(std::fabs(out.x - 123.5f) < 0.001f);
    CHECK_EQ(mig.pending_event_count(), std::size_t{0});
}

WINXNU_TEST(input_bridge_ctrl_to_command_swap) {
    InputBridge bridge(InputBridgeConfig{true});
    const auto cmd_flags = bridge.translate_modifiers(true, false, false, false, false);
    CHECK((cmd_flags & CGEventFlags::Command) != 0);
    CHECK((cmd_flags & CGEventFlags::Control) == 0);

    const auto opt_flags = bridge.translate_modifiers(false, true, false, false, false);
    CHECK((opt_flags & CGEventFlags::Alternate) != 0);

    const auto ctrl_flags = bridge.translate_modifiers(false, false, false, true, false);
    CHECK((ctrl_flags & CGEventFlags::Control) != 0);
}

WINXNU_TEST(core_animation_spring_and_bezier) {
    const auto ease = TimingFunction::ease_in_out();
    CHECK(std::fabs(ease.evaluate(0.0f) - 0.0f) < 0.001f);
    CHECK(std::fabs(ease.evaluate(1.0f) - 1.0f) < 0.001f);
    const float mid = ease.evaluate(0.5f);
    CHECK(mid > 0.3f && mid < 0.7f);

    SpringParams spring{};
    spring.mass = 1.0;
    spring.stiffness = 180.0;
    spring.damping = 14.0;
    CHECK(spring.settling_duration() > 0.1);
    CHECK(std::fabs(spring.evaluate(0.0) - 0.0) < 0.01);
    CHECK(std::fabs(spring.evaluate(spring.settling_duration()) - 1.0) < 0.05);
}

WINXNU_TEST(ca_server_presentation_layer_eval) {
    CARenderServer server;
    const auto ctx = server.create_context(100, 1);
    auto root = server.create_layer("root");
    REQUIRE(server.set_root_layer(ctx, root));

    auto anim = std::make_unique<CABasicAnimation>();
    anim->key = "fade";
    anim->key_path = "opacity";
    anim->begin_time = 0.0;
    anim->duration = 1.0;
    anim->from_value = 0.0f;
    anim->to_value = 1.0f;
    anim->has_from_value = true;
    anim->timing_function = TimingFunction::linear();

    REQUIRE(server.add_animation(root->layer_id, std::move(anim)));
    CHECK_EQ(server.active_animation_count(), std::size_t{1});

    (void)server.step_animations(0.5);
    CHECK(root->has_presentation);
    CHECK(std::fabs(root->effective_state().opacity - 0.5f) < 0.05f);

    (void)server.step_animations(1.5);
    CHECK_EQ(server.active_animation_count(), std::size_t{0});
}

WINXNU_TEST(wm_visual_mac_windows_and_menubar) {
    const fs::path dir = screenshot_dir();
    CARenderServer server;

    // 1. Light Finder-style window
    {
        auto root = build_finder_demo_tree(server, false);
        MacWindowChromeState chrome{};
        chrome.title = L"Finder \u2014 Macintosh HD";
        chrome.appearance = WindowAppearance::AquaLight;
        chrome.active = true;
        chrome.hover = TrafficLightHover::None;
        const fs::path out = dir / "wm_mac_window_light.bmp";
        REQUIRE(render_mac_window_to_bmp(out.string(), 720, 440, chrome, root));
        CHECK(is_non_blank_bmp(out));
    }

    // 2. Dark window with hover traffic-light glyphs
    {
        auto root = build_finder_demo_tree(server, true);
        MacWindowChromeState chrome{};
        chrome.title = L"Xcode \u2014 WinXNU";
        chrome.appearance = WindowAppearance::AquaDark;
        chrome.active = true;
        chrome.hover = TrafficLightHover::Group;
        const fs::path out = dir / "wm_mac_window_dark_hover.bmp";
        REQUIRE(render_mac_window_to_bmp(out.string(), 720, 440, chrome, root));
        CHECK(is_non_blank_bmp(out));
    }

    // 3. Inactive muted traffic lights
    {
        auto root = build_finder_demo_tree(server, false);
        MacWindowChromeState chrome{};
        chrome.title = L"Preview (Inactive)";
        chrome.appearance = WindowAppearance::AquaLight;
        chrome.active = false;
        chrome.hover = TrafficLightHover::None;
        const fs::path out = dir / "wm_mac_window_inactive.bmp";
        REQUIRE(render_mac_window_to_bmp(out.string(), 720, 440, chrome, root));
        CHECK(is_non_blank_bmp(out));
    }

    // 4. Floating MenuBar + open dropdown (Dark & Light)
    {
        const auto model = MenuBarModel::build_default_app_menubar("Finder", "com.apple.finder");
        const fs::path dark_out = dir / "wm_menubar_dark_dropdown.bmp";
        REQUIRE(MenuBarPopup::render_menubar_and_popup_to_bmp(
            dark_out.string(), 800, 260, model, WindowAppearance::AquaDark, 2, 1));
        CHECK(is_non_blank_bmp(dark_out));

        const fs::path light_out = dir / "wm_menubar_light_dropdown.bmp";
        REQUIRE(MenuBarPopup::render_menubar_and_popup_to_bmp(
            light_out.string(), 800, 260, model, WindowAppearance::AquaLight, 3, 0));
        CHECK(is_non_blank_bmp(light_out));
    }

    // 5. CoreAnimation spring + transform + opacity + color multi-frame sequence
    {
        auto root = server.create_layer("anim_root");
        root->bounds = RectF{0.0f, 0.0f, 640.0f, 360.0f};
        root->background_color = ColorF::rgba(22, 24, 30, 255);

        auto hero = server.create_layer("hero_card");
        hero->bounds = RectF{0.0f, 0.0f, 120.0f, 90.0f};
        hero->position = PointF{110.0f, 180.0f};
        hero->corner_radius = 16.0f;
        hero->background_color = ColorF::rgba(0, 122, 255, 255);
        root->add_sublayer(hero);

        auto move_spring = std::make_unique<CASpringAnimation>();
        move_spring->key = "move";
        move_spring->key_path = "position";
        move_spring->begin_time = 0.0;
        move_spring->from_value = PointF{110.0f, 180.0f};
        move_spring->to_value = PointF{500.0f, 180.0f};
        move_spring->spring.mass = 1.0;
        move_spring->spring.stiffness = 160.0;
        move_spring->spring.damping = 14.0;
        move_spring->sync_settling_duration();
        REQUIRE(server.add_animation(hero->layer_id, std::move(move_spring)));

        auto color_anim = std::make_unique<CABasicAnimation>();
        color_anim->key = "color";
        color_anim->key_path = "backgroundColor";
        color_anim->begin_time = 0.0;
        color_anim->duration = 0.8;
        color_anim->from_value = ColorF::rgba(0, 122, 255, 255);
        color_anim->to_value = ColorF::rgba(255, 59, 48, 255);
        color_anim->has_from_value = true;
        REQUIRE(server.add_animation(hero->layer_id, std::move(color_anim)));

        auto opacity_anim = std::make_unique<CABasicAnimation>();
        opacity_anim->key = "opacity";
        opacity_anim->key_path = "opacity";
        opacity_anim->begin_time = 0.0;
        opacity_anim->duration = 0.8;
        opacity_anim->from_value = 0.45f;
        opacity_anim->to_value = 1.0f;
        opacity_anim->has_from_value = true;
        REQUIRE(server.add_animation(hero->layer_id, std::move(opacity_anim)));

        MacWindowChromeState chrome{};
        chrome.title = L"CoreAnimation Spring Demo";
        chrome.appearance = WindowAppearance::AquaDark;
        chrome.active = true;

        const double times[3] = {0.0, 0.22, 0.75};
        std::vector<std::uint8_t> frame_bytes[3];
        for (int i = 0; i < 3; ++i) {
            (void)server.step_animations(times[i]);
            const fs::path out = dir / ("wm_anim_frame" + std::to_string(i) + ".bmp");
            REQUIRE(render_mac_window_to_bmp(out.string(), 640, 360, chrome, root));
            CHECK(is_non_blank_bmp(out));
            frame_bytes[i] = read_file_bytes(out);
        }

        // Verify genuine visible motion across frames.
        CHECK(frame_bytes[0] != frame_bytes[1]);
        CHECK(frame_bytes[1] != frame_bytes[2]);
    }
}
