#pragma once

#include "ui/app_controller.hpp"
#include "ui/tray_icon.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace clipqs::ui {

inline constexpr wchar_t kMainWindowClass[] = L"ClipQS_MainWindowClass";
inline constexpr wchar_t kShowMainBroadcastName[] = L"ClipQS_ShowMainWindow_v1";

class MainWindow {
public:
    MainWindow(HINSTANCE hinst, AppController& controller, UINT show_msg_id);
    ~MainWindow();

    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;

    bool create(bool start_minimized);
    HWND hwnd() const { return hwnd_; }
    void show_and_focus();

private:
    static LRESULT CALLBACK static_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT wnd_proc(UINT msg, WPARAM wp, LPARAM lp);

    void create_controls();
    void update_connection_ui();
    void update_transfer_ui(const clipqs::transfer::TransferSnapshot& snap);
    void handle_pairing_approval_request();
    void paint_background(HDC hdc);
    void paint_owner_button(const DRAWITEMSTRUCT* dis);
    void paint_pair_button(const DRAWITEMSTRUCT* dis);
    void draw_status_dot(HDC hdc, int x, int y, int diameter, COLORREF color, COLORREF bg);
    void open_pairing();
    void open_settings();
    void handle_update_state_changed();
    bool launch_verified_installer_if_ready();
    void apply_global_hotkey(bool enabled, UINT modifiers, UINT vk);
    void update_input_hint_state();
    void trigger_send_from_input();

    HINSTANCE hinst_ = nullptr;
    AppController& controller_;
    UINT show_broadcast_msg_ = 0;
    HWND hwnd_ = nullptr;
    TrayIcon tray_;

    HFONT font_header_ = nullptr;
    HFONT font_sub_ = nullptr;
    HFONT font_card_title_ = nullptr;
    HFONT font_body_ = nullptr;
    HFONT font_btn_primary_ = nullptr;
    HFONT font_hint_bold_ = nullptr;
    HBRUSH brush_bg_ = nullptr;
    HBRUSH brush_card_ = nullptr;
    HICON header_icon_ = nullptr;
    HICON send_icon_ = nullptr;
    HICON qr_icon_ = nullptr;
    HICON settings_icon_ = nullptr;
    HWND tooltip_ = nullptr;

    HWND lbl_server_meta_ = nullptr;
    HWND lbl_peer_status_ = nullptr;
    HWND lbl_peer_detail_ = nullptr;
    HWND lbl_input_title_ = nullptr;
    HWND edit_input_ = nullptr;
    HWND btn_clear_input_ = nullptr;
    HWND lbl_input_hint_ = nullptr;
    HWND btn_send_ = nullptr;
    HWND btn_cancel_ = nullptr;
    HWND progress_bar_ = nullptr;
    HWND lbl_transfer_state_ = nullptr;
    HWND lbl_transfer_meta_ = nullptr;
    HWND btn_pair_ = nullptr;
    HWND btn_settings_ = nullptr;
    HWND btn_exit_ = nullptr;
    HWND btn_exit_full_ = nullptr;

    bool allow_real_close_ = false;
    bool chooser_open_ = false;
    bool settings_open_ = false;
    bool hotkey_registered_ = false;
    bool hotkey_conflict_ = false;
    bool input_has_text_ = false;
    bool peer_connected_ = false;
    bool pair_btn_hovered_ = false;
    bool update_available_ = false;
    std::string available_update_version_;
};

}  // namespace clipqs::ui
