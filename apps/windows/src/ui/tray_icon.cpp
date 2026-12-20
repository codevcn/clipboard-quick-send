#include "ui/tray_icon.hpp"

#include "resource.h"
#include "ui/win_ui_helpers.hpp"

#include <algorithm>
#include <cstring>

namespace clipqs::ui {

TrayIcon::~TrayIcon() {
    remove();
}

bool TrayIcon::create(HWND hwnd, HINSTANCE hinst, UINT callback_msg) {
    hwnd_ = hwnd;
    hinst_ = hinst;
    callback_msg_ = callback_msg;

    const int cx = GetSystemMetrics(SM_CXSMICON);
    const int cy = GetSystemMetrics(SM_CYSMICON);
    light_icon_ = static_cast<HICON>(LoadImageW(
        hinst_, MAKEINTRESOURCEW(IDI_TRAY_LIGHT), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR));
    dark_icon_ = static_cast<HICON>(LoadImageW(
        hinst_, MAKEINTRESOURCEW(IDI_TRAY_DARK), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR));
    if (!light_icon_) {
        light_icon_ = LoadIconW(hinst_, MAKEINTRESOURCEW(IDI_APP_ICON));
    }
    if (!dark_icon_) {
        dark_icon_ = light_icon_;
    }

    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = 1;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = callback_msg_;
    nid.hIcon = load_themed_tray_icon();
    wcsncpy_s(nid.szTip, L"Clipboard Quick Send — Sẵn sàng", _TRUNCATE);
    added_ = (Shell_NotifyIconW(NIM_ADD, &nid) == TRUE);
    if (added_) {
        nid.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &nid);
    }
    return added_;
}

void TrayIcon::remove() {
    if (added_ && hwnd_) {
        NOTIFYICONDATAW nid = {};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        added_ = false;
    }
    if (dark_icon_ && dark_icon_ != light_icon_) {
        DestroyIcon(dark_icon_);
    }
    dark_icon_ = nullptr;
    if (light_icon_) {
        DestroyIcon(light_icon_);
        light_icon_ = nullptr;
    }
}

HICON TrayIcon::load_themed_tray_icon() const {
    // Taskbar uses light theme -> dark icon; dark taskbar -> light icon.
    return is_windows_taskbar_light_theme() ? dark_icon_ : light_icon_;
}

void TrayIcon::refresh_theme_icon() {
    if (!added_ || !hwnd_) {
        return;
    }
    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = 1;
    nid.uFlags = NIF_ICON;
    nid.hIcon = load_themed_tray_icon();
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayIcon::set_tooltip(std::string_view text_utf8) {
    if (!added_ || !hwnd_) {
        return;
    }
    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = 1;
    nid.uFlags = NIF_TIP;
    const std::wstring w = to_wide(text_utf8);
    wcsncpy_s(nid.szTip, w.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayIcon::show_notification(std::string_view title_utf8, std::string_view body_utf8, bool is_error) {
    if (!added_ || !hwnd_) {
        return;
    }
    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = 1;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = is_error ? NIIF_WARNING : NIIF_INFO;
    const std::wstring wt = to_wide(title_utf8);
    const std::wstring wb = to_wide(body_utf8);
    wcsncpy_s(nid.szInfoTitle, wt.c_str(), _TRUNCATE);
    wcsncpy_s(nid.szInfo, wb.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayIcon::show_context_menu(bool has_connected_peer, std::string_view available_update_version) {
    if (!hwnd_) {
        return;
    }
    HMENU menu = CreatePopupMenu();
    if (!menu) {
        return;
    }
    AppendMenuW(menu, MF_STRING, kTrayCmdShowMain, L"Mở Clipboard Quick Send");
    AppendMenuW(
        menu,
        MF_STRING | (has_connected_peer ? MF_ENABLED : MF_GRAYED),
        kTrayCmdSendToPhone,
        L"Gửi clipboard đến điện thoại");
    AppendMenuW(menu, MF_STRING, kTrayCmdOpenPairing, L"Ghép nối thiết bị (QR)");
    AppendMenuW(menu, MF_STRING, kTrayCmdOpenSettings, L"Cài đặt");
    if (!available_update_version.empty()) {
        std::wstring upd_label = L"Có bản cập nhật mới (v" + to_wide(available_update_version) + L")…";
        AppendMenuW(menu, MF_STRING, kTrayCmdOpenUpdates, upd_label.c_str());
    } else {
        AppendMenuW(menu, MF_STRING, kTrayCmdOpenUpdates, L"Kiểm tra cập nhật…");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kTrayCmdExit, L"Thoát");
    SetMenuDefaultItem(menu, kTrayCmdShowMain, FALSE);

    POINT pt = {};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    const UINT cmd = static_cast<UINT>(TrackPopupMenu(
        menu,
        TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN,
        pt.x,
        pt.y,
        0,
        hwnd_,
        nullptr));
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);

    if (cmd != 0) {
        PostMessageW(hwnd_, WM_COMMAND, MAKEWPARAM(cmd, 0), 0);
    }
}

}  // namespace clipqs::ui
