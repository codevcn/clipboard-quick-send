#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>

#include <string>
#include <string_view>

namespace clipqs::ui {

enum TrayMenuCommand : UINT {
    kTrayCmdShowMain = 40001,
    kTrayCmdSendToPhone = 40002,
    kTrayCmdOpenPairing = 40003,
    kTrayCmdOpenSettings = 40004,
    kTrayCmdExit = 40005,
    kTrayCmdOpenUpdates = 40006,
};

class TrayIcon {
public:
    TrayIcon() = default;
    ~TrayIcon();

    TrayIcon(const TrayIcon&) = delete;
    TrayIcon& operator=(const TrayIcon&) = delete;

    bool create(HWND hwnd, HINSTANCE hinst, UINT callback_msg);
    void remove();
    void refresh_theme_icon();
    void set_tooltip(std::string_view text_utf8);
    void show_notification(std::string_view title_utf8, std::string_view body_utf8, bool is_error = false);
    void show_context_menu(bool has_connected_peer, std::string_view available_update_version = {});

private:
    HICON load_themed_tray_icon() const;

    HWND hwnd_ = nullptr;
    HINSTANCE hinst_ = nullptr;
    UINT callback_msg_ = 0;
    HICON light_icon_ = nullptr;
    HICON dark_icon_ = nullptr;
    bool added_ = false;
};

}  // namespace clipqs::ui
