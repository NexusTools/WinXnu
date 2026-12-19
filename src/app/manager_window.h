#pragma once

#include "app/app_settings.h"
#include "common/status.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace winxnu::app {

enum class ThemeMode : std::uint8_t {
    System = 0,
    Light = 1,
    Dark = 2,
};

struct ManagerWindowOptions {
    std::filesystem::path winxnu_exe_path;
    std::filesystem::path winxnu_app_exe_path;
    std::optional<std::filesystem::path> settings_path_override;
    std::optional<std::filesystem::path> start_menu_dir_override;
    int initial_tab = -1;
    bool show_window = true;
    ThemeMode theme = ThemeMode::System;
};

struct FluentPalette {
    COLORREF canvas;
    COLORREF sidebar;
    COLORREF card;
    COLORREF card_border;
    COLORREF text_primary;
    COLORREF text_secondary;
    COLORREF accent;
    COLORREF accent_hover;
    COLORREF accent_pressed;
    COLORREF text_on_accent;
    COLORREF control_bg;
    COLORREF control_hover;
    COLORREF control_pressed;
    COLORREF control_border;
    COLORREF nav_hover;
    COLORREF nav_active;
    COLORREF input_bg;
    COLORREF track_bg;
    COLORREF status_ok;
    COLORREF status_warn;
    bool is_dark;
};

struct CardRect {
    int x_dip;
    int y_dip;
    int w_dip;
    int h_dip;
};

struct InputBoxRect {
    int x_dip;
    int y_dip;
    int w_dip;
    int h_dip;
};

class WinXnuManagerWindow {
public:
    WinXnuManagerWindow() = default;
    ~WinXnuManagerWindow();

    WinXnuManagerWindow(const WinXnuManagerWindow&) = delete;
    WinXnuManagerWindow& operator=(const WinXnuManagerWindow&) = delete;

    [[nodiscard]] Status create(const ManagerWindowOptions& opts);
    void select_tab(int tab_index);
    [[nodiscard]] int active_tab() const noexcept { return active_tab_; }
    [[nodiscard]] bool check_active_tab_layout_no_overlaps(std::string* out_diag = nullptr) const;
    [[nodiscard]] Status capture_screenshot_bmp(const std::filesystem::path& bmp_path) const;
    int run_message_loop();
    void destroy();

    [[nodiscard]] HWND hwnd() const noexcept { return hwnd_; }
    [[nodiscard]] const AppSettings& settings() const noexcept { return settings_; }
    [[nodiscard]] bool is_dark_theme() const noexcept { return palette_.is_dark; }

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handle_message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    int scale_dip(int dip) const noexcept;
    void init_theme(ThemeMode mode);
    void apply_dwm_chrome();
    void create_fonts();
    void create_brushes();
    void destroy_brushes();
    void create_controls();
    void apply_listview_theme();

    HWND make_ctrl(int tab, DWORD ex_style, const wchar_t* cls, const wchar_t* text,
                   DWORD style, int x_dip, int y_dip, int w_dip, int h_dip, int id, HFONT font = nullptr);
    HWND make_button(int tab, const wchar_t* text, int x_dip, int y_dip, int w_dip, int h_dip, int id, bool primary);
    HWND make_toggle(int tab, const wchar_t* label, int x_dip, int y_dip, int w_dip, int h_dip, int id, bool initial_on);

    void paint_window(HDC hdc);
    void draw_owner_item(const DRAWITEMSTRUCT* dis);
    void draw_nav_item(HDC hdc, int index, const RECT& rc);
    void draw_fluent_button(HDC hdc, const DRAWITEMSTRUCT* dis, bool primary);
    void draw_fluent_toggle(HDC hdc, const DRAWITEMSTRUCT* dis, bool on);
    void draw_progress_bar(HDC hdc);

    bool get_toggle(HWND h) const noexcept;
    void set_toggle(HWND h, bool on);
    void toggle_switch(HWND h);

    void on_command(int id, int notify_code);
    void on_browse_installer();
    void on_browse_apfs_dir();
    void on_install_clicked(bool clean_reinstall);
    void on_update_clicked();
    void on_refresh_drives();
    void on_toggle_drive_visibility();
    void on_toggle_drive_readonly();
    void on_reset_drives_defaults();
    void on_save_drives();
    void on_save_general();
    void on_register_dmg();
    void on_unregister_dmg();
    void on_sync_start_menu();
    void on_refresh_devices();
    void on_test_network();
    void on_test_audio();
    void on_toggle_usb_passthrough();
    void on_disable_all_usb();
    void on_save_devices();
    void on_reboot_kernel();
    void on_stop_session();
    void on_run_diagnostics();

    void load_settings_to_ui();
    void read_general_ui_to_settings();
    void read_drives_ui_to_settings();
    void update_disc_format_label();
    void update_apfs_capacity_label();
    void update_kernel_status_summary();
    void append_log(const std::string& text);
    void join_worker();

    ManagerWindowOptions opts_;
    std::filesystem::path settings_path_;
    AppSettings settings_;
    FluentPalette palette_{};

    ULONG_PTR gdiplus_token_ = 0;
    HWND hwnd_ = nullptr;
    UINT dpi_ = 96;
    int active_tab_ = 0;
    int progress_percent_ = 0;
    int hovered_nav_ = -1;

    HFONT font_ui_ = nullptr;
    HFONT font_ui_bold_ = nullptr;
    HFONT font_page_title_ = nullptr;
    HFONT font_brand_ = nullptr;
    HFONT font_caption_ = nullptr;
    HFONT font_mono_ = nullptr;

    HBRUSH brush_canvas_ = nullptr;
    HBRUSH brush_sidebar_ = nullptr;
    HBRUSH brush_card_ = nullptr;
    HBRUSH brush_input_ = nullptr;

    std::array<std::vector<HWND>, 5> tab_controls_;
    std::array<std::vector<CardRect>, 5> tab_cards_;
    std::array<std::vector<InputBoxRect>, 5> tab_inputs_;
    std::unordered_map<int, bool> primary_buttons_;
    std::unordered_map<int, bool> toggle_states_;
    std::vector<HostDriveInfo> cached_drives_;

    // Navigation rail buttons (always visible)
    std::array<HWND, 5> nav_buttons_{};

    // Page header controls (updated on tab switch)
    HWND page_title_ = nullptr;
    HWND page_subtitle_ = nullptr;

    // Tab 0 controls
    HWND t0_disc_edit_ = nullptr;
    HWND t0_disc_format_ = nullptr;
    HWND t0_apfs_edit_ = nullptr;
    HWND t0_apfs_cap_ = nullptr;
    HWND t0_chk_dmg_ = nullptr;
    HWND t0_chk_startmenu_ = nullptr;
    HWND t0_status_ = nullptr;
    HWND t0_btn_install_ = nullptr;
    HWND t0_btn_reinstall_ = nullptr;
    HWND t0_btn_update_ = nullptr;

    // Tab 1 controls
    HWND t1_mount_root_ = nullptr;
    HWND t1_chk_volumes_ = nullptr;
    HWND t1_chk_def_vis_ = nullptr;
    HWND t1_chk_def_ro_ = nullptr;
    HWND t1_chk_isolate_ = nullptr;
    HWND t1_listview_ = nullptr;

    // Tab 2 controls
    HWND t2_chk_swap_ctrl_ = nullptr;
    HWND t2_chk_native_frame_ = nullptr;
    HWND t2_chk_dmg_open_ = nullptr;
    HWND t2_btn_gpu_sw_ = nullptr;
    HWND t2_btn_gpu_vk_ = nullptr;
    GpuBackend t2_gpu_selected_ = GpuBackend::SoftwareDComp;
    HWND t2_hw_info_ = nullptr;
    HWND t2_status_ = nullptr;

    // Tab 3 controls (Devices & USB)
    HWND t3_net_status_ = nullptr;
    HWND t3_audio_status_ = nullptr;
    HWND t3_hw_test_result_ = nullptr;
    HWND t3_chk_allow_hid_ = nullptr;
    HWND t3_usb_listview_ = nullptr;

    // Tab 4 controls (Kernel & Maintenance)
    HWND t4_summary_ = nullptr;
    HWND t4_log_ = nullptr;

    // Background worker for install/update
    std::thread worker_;
    std::atomic<bool> worker_busy_{false};
};

} // namespace winxnu::app
