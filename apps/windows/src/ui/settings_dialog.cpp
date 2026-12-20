#include "ui/settings_dialog.hpp"

#include "discovery/network_utils.hpp"
#include "app_version.h"
#include "resource.h"
#include "ui/win_ui_helpers.hpp"

#include <commctrl.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace clipqs::ui {
namespace {

constexpr int kIdChkAutoStart = 3001;
constexpr int kIdChkMinToTray = 3002;
constexpr int kIdChkConfirmRecv = 3003;
constexpr int kIdListDevices = 3004;
constexpr int kIdBtnRevoke = 3005;
constexpr int kIdBtnSave = 3006;
constexpr int kIdBtnCancel = 3007;
constexpr int kIdChkGlobalHotkey = 3008;
constexpr int kIdBtnAbout = 3009;
constexpr int kIdEditHotkey = 3010;
constexpr int kIdBtnRecordHotkey = 3011;
constexpr int kIdBtnResetHotkey = 3012;
constexpr int kIdChkAutoCheckUpdates = 3013;
constexpr int kIdBtnUpdateAction = 3014;
constexpr UINT_PTR kHotkeySubclassId = 201;

constexpr int kIdAboutBtnGithub = 3101;
constexpr int kIdAboutBtnLicenses = 3102;
constexpr int kIdAboutBtnClose = 3103;

struct AboutDialogState {
    AppController* controller = nullptr;
    HINSTANCE hinst = nullptr;
    HICON logo_icon = nullptr;
    HFONT title_font = nullptr;
    HFONT ver_font = nullptr;
    HFONT body_font = nullptr;
    HWND lbl_version = nullptr;
    bool open = true;
};

std::filesystem::path exe_directory() {
    wchar_t buf[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        return {};
    }
    return std::filesystem::path(std::wstring(buf, n)).parent_path();
}

LRESULT CALLBACK about_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<AboutDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            st = static_cast<AboutDialogState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            st->title_font = create_ui_font(hwnd, 12, FW_BOLD);
            st->ver_font = create_ui_font(hwnd, 9, FW_SEMIBOLD);
            st->body_font = create_ui_font(hwnd, 9, FW_NORMAL);
            st->logo_icon = static_cast<HICON>(LoadImageW(
                st->hinst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
                dpi_scale(hwnd, 40), dpi_scale(hwnd, 40), LR_DEFAULTCOLOR));

            HWND lbl_name = CreateWindowW(
                L"STATIC", L"Clipboard Quick Send",
                WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
                dpi_scale(hwnd, 86), dpi_scale(hwnd, 18), dpi_scale(hwnd, 360), dpi_scale(hwnd, 26),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(lbl_name, WM_SETFONT, reinterpret_cast<WPARAM>(st->title_font), TRUE);

            const std::wstring ver_text = to_wide("Phiên bản " + std::string(CLIPQS_VERSION_STR) + " (Windows x64)");
            st->lbl_version = CreateWindowW(
                L"STATIC", ver_text.c_str(),
                WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
                dpi_scale(hwnd, 86), dpi_scale(hwnd, 45), dpi_scale(hwnd, 360), dpi_scale(hwnd, 20),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(st->lbl_version, WM_SETFONT, reinterpret_cast<WPARAM>(st->ver_font), TRUE);

            HWND lbl_desc = CreateWindowW(
                L"STATIC",
                L"Cầu nối truyền nhanh văn bản & ảnh giữa Windows và Android qua mạng nội bộ (LAN). Mã hóa TLS, chỉ hoạt động khi bạn bấm nút — không theo dõi clipboard nền, không qua cloud và không lưu lịch sử. Tùy chọn kiểm tra metadata phiên bản mới từ GitHub có thể tắt trong Cài đặt.",
                WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
                dpi_scale(hwnd, 22), dpi_scale(hwnd, 82), dpi_scale(hwnd, 424), dpi_scale(hwnd, 66),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(lbl_desc, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            const auto id = st->controller->identity();
            const std::string server_name = id ? id->server_name : "Windows";
            const std::string tech =
                "Tên máy chủ: " + server_name + "\r\n" +
                "Cổng TLS: " + std::to_string(st->controller->bound_port()) +
                "  •  mDNS: " + (st->controller->mdns_active() ? "Đang bật" : "Không hoạt động") + "\r\n" +
                "Bảo mật: WSS + HTTPS (TLS SPKI/SHA-256 pinning)\r\n" +
                "Mã nguồn: https://github.com/codevcn/clipboard-quick-send";
            HWND lbl_tech = CreateWindowW(
                L"STATIC", to_wide(tech).c_str(),
                WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
                dpi_scale(hwnd, 22), dpi_scale(hwnd, 158), dpi_scale(hwnd, 424), dpi_scale(hwnd, 78),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(lbl_tech, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            HWND btn_github = CreateWindowW(
                L"BUTTON", L"Mở GitHub",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                dpi_scale(hwnd, 22), dpi_scale(hwnd, 252), dpi_scale(hwnd, 108), dpi_scale(hwnd, 32),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdAboutBtnGithub)), nullptr, nullptr);
            SendMessageW(btn_github, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            HWND btn_lic = CreateWindowW(
                L"BUTTON", L"Giấy phép bên thứ ba",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                dpi_scale(hwnd, 138), dpi_scale(hwnd, 252), dpi_scale(hwnd, 168), dpi_scale(hwnd, 32),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdAboutBtnLicenses)), nullptr, nullptr);
            SendMessageW(btn_lic, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            HWND btn_close = CreateWindowW(
                L"BUTTON", L"Đóng",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                dpi_scale(hwnd, 356), dpi_scale(hwnd, 252), dpi_scale(hwnd, 90), dpi_scale(hwnd, 32),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdAboutBtnClose)), nullptr, nullptr);
            SendMessageW(btn_close, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            const int bx = dpi_scale(hwnd, 22);
            const int by = dpi_scale(hwnd, 14);
            const int bs = dpi_scale(hwnd, 52);
            const int br = dpi_scale(hwnd, 12);
            HBRUSH badge_br = CreateSolidBrush(kColorSlateDark);
            HPEN badge_pen = CreatePen(PS_SOLID, 1, kColorSlateDark);
            HGDIOBJ old_br = SelectObject(hdc, badge_br);
            HGDIOBJ old_pen = SelectObject(hdc, badge_pen);
            RoundRect(hdc, bx, by, bx + bs, by + bs, br, br);
            SelectObject(hdc, old_br);
            SelectObject(hdc, old_pen);
            DeleteObject(badge_pen);
            DeleteObject(badge_br);
            if (st && st->logo_icon) {
                const int icon_sz = dpi_scale(hwnd, 40);
                DrawIconEx(
                    hdc,
                    bx + (bs - icon_sz) / 2,
                    by + (bs - icon_sz) / 2,
                    st->logo_icon,
                    icon_sz, icon_sz,
                    0, nullptr, DI_NORMAL);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            HDC hdc = reinterpret_cast<HDC>(wp);
            SetBkMode(hdc, TRANSPARENT);
            if (st && reinterpret_cast<HWND>(lp) == st->lbl_version) {
                SetTextColor(hdc, kColorTeal);
            } else {
                SetTextColor(hdc, kColorSlateDark);
            }
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
        }
        case WM_COMMAND:
            if (LOWORD(wp) == kIdAboutBtnGithub) {
                ShellExecuteW(
                    hwnd, L"open",
                    L"https://github.com/codevcn/clipboard-quick-send",
                    nullptr, nullptr, SW_SHOWNORMAL);
            } else if (LOWORD(wp) == kIdAboutBtnLicenses) {
                const auto lic_path = exe_directory() / L"THIRD_PARTY_LICENSES.txt";
                if (std::filesystem::exists(lic_path)) {
                    ShellExecuteW(hwnd, L"open", lic_path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                } else {
                    MessageBoxW(
                        hwnd,
                        L"Không tìm thấy tệp THIRD_PARTY_LICENSES.txt trong thư mục cài đặt.",
                        L"Giấy phép bên thứ ba",
                        MB_OK | MB_ICONINFORMATION);
                }
            } else if (LOWORD(wp) == kIdAboutBtnClose) {
                DestroyWindow(hwnd);
            }
            return 0;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (st) {
                if (st->logo_icon) DestroyIcon(st->logo_icon);
                if (st->title_font) DeleteObject(st->title_font);
                if (st->ver_font) DeleteObject(st->ver_font);
                if (st->body_font) DeleteObject(st->body_font);
                st->open = false;
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void register_about_class_once(HINSTANCE hinst) {
    static bool registered = false;
    if (registered) return;
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = about_wnd_proc;
    wc.hInstance = hinst;
    wc.hIcon = LoadIconW(hinst, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = L"ClipQS_AboutDialog";
    RegisterClassExW(&wc);
    registered = true;
}

void show_about_modal(HWND parent, HINSTANCE hinst, AppController& controller) {
    register_about_class_once(hinst);
    AboutDialogState st;
    st.controller = &controller;
    st.hinst = hinst;

    const int w = dpi_scale(parent, 480);
    const int h = dpi_scale(parent, 336);
    RECT pr = {};
    GetWindowRect(parent, &pr);
    const int x = pr.left + (std::max)(0L, ((pr.right - pr.left) - w) / 2);
    const int y = pr.top + (std::max)(0L, ((pr.bottom - pr.top) - h) / 2);

    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        L"ClipQS_AboutDialog",
        L"Giới thiệu — Clipboard Quick Send",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, w, h,
        parent, nullptr, hinst, &st);
    if (!dlg) return;

    EnableWindow(parent, FALSE);
    MSG msg;
    while (st.open && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    EnableWindow(parent, TRUE);
    SetForegroundWindow(parent);
}

struct SettingsDialogState {
    AppController* controller = nullptr;
    HINSTANCE hinst = nullptr;
    HWND hwnd = nullptr;
    HWND chk_autostart = nullptr;
    HWND chk_min_tray = nullptr;
    HWND lbl_min_tray_note = nullptr;
    HWND chk_confirm_recv = nullptr;
    HWND chk_global_hotkey = nullptr;
    HWND edit_hotkey = nullptr;
    HWND btn_record_hotkey = nullptr;
    HWND btn_reset_hotkey = nullptr;
    HWND lbl_hotkey_note = nullptr;
    HWND chk_auto_check_updates = nullptr;
    HWND lbl_upd_title = nullptr;
    HWND lbl_upd_status = nullptr;
    HWND progress_upd = nullptr;
    HWND btn_upd_action = nullptr;
    HWND list_devices = nullptr;
    HFONT title_font = nullptr;
    HFONT body_font = nullptr;
    HFONT note_font = nullptr;
    HBRUSH brush_upd_card = nullptr;
    HICON save_icon = nullptr;
    bool upd_has_available = false;
    UINT pending_hotkey_mods = MOD_CONTROL | MOD_ALT;
    UINT pending_hotkey_vk = '8';
    bool capturing_hotkey = false;
    bool hotkey_conflict = false;
    std::vector<clipqs::security::TrustedDevice> devices;
    bool open = true;
    bool saved = false;
};

void refresh_hotkey_display(SettingsDialogState* st) {
    if (!st || !st->edit_hotkey || !st->btn_record_hotkey) return;
    if (st->capturing_hotkey) {
        SetWindowTextW(st->edit_hotkey, L"Nhấn tổ hợp phím…");
        SetWindowTextW(st->btn_record_hotkey, L"Hủy (Esc)");
    } else {
        SetWindowTextW(st->edit_hotkey, format_hotkey_label(st->pending_hotkey_mods, st->pending_hotkey_vk).c_str());
        SetWindowTextW(st->btn_record_hotkey, L"Đổi phím tắt");
    }
}

LRESULT CALLBACK hotkey_edit_subclass_proc(
    HWND hwnd,
    UINT msg,
    WPARAM wp,
    LPARAM lp,
    UINT_PTR subclass_id,
    DWORD_PTR ref_data) {
    auto* st = reinterpret_cast<SettingsDialogState*>(ref_data);
    if (st && st->capturing_hotkey) {
        if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
            if (wp == VK_ESCAPE) {
                st->capturing_hotkey = false;
                refresh_hotkey_display(st);
                return 0;
            }
            // Ignore standalone modifier key presses while waiting for the main key.
            if (wp == VK_CONTROL || wp == VK_LCONTROL || wp == VK_RCONTROL ||
                wp == VK_MENU || wp == VK_LMENU || wp == VK_RMENU ||
                wp == VK_SHIFT || wp == VK_LSHIFT || wp == VK_RSHIFT ||
                wp == VK_LWIN || wp == VK_RWIN) {
                return 0;
            }
            UINT mods = 0;
            if (GetKeyState(VK_CONTROL) & 0x8000) mods |= MOD_CONTROL;
            if (GetKeyState(VK_MENU) & 0x8000) mods |= MOD_ALT;
            if (GetKeyState(VK_SHIFT) & 0x8000) mods |= MOD_SHIFT;
            const UINT vk = static_cast<UINT>(wp);
            if (!is_valid_custom_hotkey(mods, vk)) {
                SetWindowTextW(st->edit_hotkey, L"Cần Ctrl/Alt/Shift + phím");
                return 0;
            }
            st->pending_hotkey_mods = mods;
            st->pending_hotkey_vk = vk;
            st->capturing_hotkey = false;
            refresh_hotkey_display(st);
            return 0;
        }
        if (msg == WM_CHAR || msg == WM_SYSCHAR || msg == WM_SYSKEYUP) {
            return 0;
        }
    }
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, hotkey_edit_subclass_proc, subclass_id);
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

void draw_amber_dot(HDC hdc, int x, int y, int diameter, COLORREF color, COLORREF bg) {
    if (diameter <= 0) return;
    std::vector<DWORD> pixels(static_cast<std::size_t>(diameter) * static_cast<std::size_t>(diameter));
    const double cx = (diameter - 1) * 0.5;
    const double cy = (diameter - 1) * 0.5;
    const double r = diameter * 0.5 - 0.5;
    const double fr = GetRValue(color), fg = GetGValue(color), fb = GetBValue(color);
    const double br = GetRValue(bg), bgc = GetGValue(bg), bb = GetBValue(bg);
    for (int py = 0; py < diameter; ++py) {
        for (int px = 0; px < diameter; ++px) {
            const double d = std::hypot(px - cx, py - cy);
            const double cov = (std::max)(0.0, (std::min)(1.0, r + 0.5 - d));
            const DWORD out_r = static_cast<DWORD>(fr * cov + br * (1.0 - cov) + 0.5);
            const DWORD out_g = static_cast<DWORD>(fg * cov + bgc * (1.0 - cov) + 0.5);
            const DWORD out_b = static_cast<DWORD>(fb * cov + bb * (1.0 - cov) + 0.5);
            pixels[static_cast<std::size_t>(py) * static_cast<std::size_t>(diameter) + static_cast<std::size_t>(px)] =
                (out_r << 16) | (out_g << 8) | out_b;
        }
    }
    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = diameter;
    bmi.bmiHeader.biHeight = -diameter;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    SetDIBitsToDevice(
        hdc, x, y, static_cast<DWORD>(diameter), static_cast<DWORD>(diameter),
        0, 0, 0, static_cast<UINT>(diameter),
        pixels.data(), &bmi, DIB_RGB_COLORS);
}

void refresh_update_section(SettingsDialogState* st) {
    if (!st || !st->lbl_upd_title || !st->lbl_upd_status || !st->btn_upd_action || !st->progress_upd) {
        return;
    }
    const auto u = st->controller->update_state_snapshot();
    st->upd_has_available = u.available_info.has_value();

    if (u.available_info.has_value()) {
        SetWindowTextW(
            st->lbl_upd_title,
            to_wide("Có bản cập nhật mới: v" + u.available_info->version).c_str());
    } else {
        SetWindowTextW(st->lbl_upd_title, L"Cập nhật ứng dụng");
    }
    SetWindowTextW(st->lbl_upd_status, to_wide(u.status_message).c_str());

    const bool downloading = (u.phase == UpdateUiPhase::Downloading);
    const bool checking = (u.phase == UpdateUiPhase::Checking);
    ShowWindow(st->progress_upd, downloading ? SW_SHOW : SW_HIDE);
    SendMessageW(st->progress_upd, PBM_SETPOS, static_cast<WPARAM>(u.progress_pct), 0);

    if (downloading) {
        SetWindowTextW(st->btn_upd_action, L"Hủy tải");
        EnableWindow(st->btn_upd_action, TRUE);
    } else if (checking) {
        SetWindowTextW(st->btn_upd_action, L"Đang kiểm tra…");
        EnableWindow(st->btn_upd_action, FALSE);
    } else if (u.available_info.has_value()) {
        SetWindowTextW(st->btn_upd_action, L"Cập nhật ngay");
        EnableWindow(st->btn_upd_action, TRUE);
    } else {
        SetWindowTextW(st->btn_upd_action, L"Kiểm tra cập nhật");
        EnableWindow(st->btn_upd_action, TRUE);
    }

    RECT card_rc = {
        dpi_scale(st->hwnd, 20), dpi_scale(st->hwnd, 236),
        dpi_scale(st->hwnd, 488), dpi_scale(st->hwnd, 344)};
    InvalidateRect(st->hwnd, &card_rc, TRUE);
    InvalidateRect(st->lbl_upd_title, nullptr, TRUE);
    InvalidateRect(st->lbl_upd_status, nullptr, TRUE);
}

void refresh_device_list(SettingsDialogState* st) {
    SendMessageW(st->list_devices, LB_RESETCONTENT, 0, 0);
    st->devices = st->controller->trust_store().list_devices();
    for (const auto& d : st->devices) {
        const std::string line = d.device_name + "  [" + d.device_id.substr(0, 8) + "...]";
        SendMessageW(st->list_devices, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(to_wide(line).c_str()));
    }
    if (!st->devices.empty()) {
        SendMessageW(st->list_devices, LB_SETCURSEL, 0, 0);
    }
}

LRESULT CALLBACK settings_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<SettingsDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            st = static_cast<SettingsDialogState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            st->hwnd = hwnd;
            st->title_font = create_ui_font(hwnd, 10, FW_SEMIBOLD);
            st->body_font = create_ui_font(hwnd, 9, FW_NORMAL);
            st->note_font = create_ui_font(hwnd, 8, FW_NORMAL);
            st->brush_upd_card = CreateSolidBrush(RGB(0xF8, 0xFA, 0xFC));
            st->save_icon = static_cast<HICON>(LoadImageW(
                st->hinst, MAKEINTRESOURCEW(IDI_SAVE_ACTION), IMAGE_ICON,
                dpi_scale(hwnd, 16), dpi_scale(hwnd, 16), LR_DEFAULTCOLOR));

            const auto cfg = st->controller->get_settings();
            st->pending_hotkey_mods = cfg.hotkey_modifiers;
            st->pending_hotkey_vk = cfg.hotkey_vk;

            HWND lbl_gen = CreateWindowW(
                L"STATIC", L"Tùy chọn ứng dụng",
                WS_CHILD | WS_VISIBLE,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 12), dpi_scale(hwnd, 468), dpi_scale(hwnd, 20),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(lbl_gen, WM_SETFONT, reinterpret_cast<WPARAM>(st->title_font), TRUE);

            st->chk_autostart = CreateWindowW(
                L"BUTTON", L"Khởi động cùng Windows (tùy chọn)",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 36), dpi_scale(hwnd, 468), dpi_scale(hwnd, 22),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdChkAutoStart)), nullptr, nullptr);
            SendMessageW(st->chk_autostart, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);
            SendMessageW(st->chk_autostart, BM_SETCHECK, cfg.start_with_windows ? BST_CHECKED : BST_UNCHECKED, 0);

            st->chk_min_tray = CreateWindowW(
                L"BUTTON", L"Ẩn xuống khay hệ thống khi bấm [X] (tiếp tục chờ nhận dữ liệu)",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 60), dpi_scale(hwnd, 468), dpi_scale(hwnd, 22),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdChkMinToTray)), nullptr, nullptr);
            SendMessageW(st->chk_min_tray, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);
            SendMessageW(st->chk_min_tray, BM_SETCHECK, cfg.minimize_to_tray ? BST_CHECKED : BST_UNCHECKED, 0);

            st->lbl_min_tray_note = CreateWindowW(
                L"STATIC", L"Không ngầm theo dõi clipboard, bạn thoát hẳn ứng dụng bằng icon ở khay hệ thống",
                WS_CHILD | WS_VISIBLE,
                dpi_scale(hwnd, 40), dpi_scale(hwnd, 82), dpi_scale(hwnd, 448), dpi_scale(hwnd, 28),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(st->lbl_min_tray_note, WM_SETFONT, reinterpret_cast<WPARAM>(st->note_font), TRUE);

            st->chk_confirm_recv = CreateWindowW(
                L"BUTTON", L"Hỏi xác nhận trước khi ghi đè clipboard máy tính",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 112), dpi_scale(hwnd, 468), dpi_scale(hwnd, 22),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdChkConfirmRecv)), nullptr, nullptr);
            SendMessageW(st->chk_confirm_recv, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);
            SendMessageW(st->chk_confirm_recv, BM_SETCHECK, cfg.require_receive_confirmation ? BST_CHECKED : BST_UNCHECKED, 0);

            st->chk_global_hotkey = CreateWindowW(
                L"BUTTON", L"Bật phím tắt nhanh để mở ứng dụng:",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 136), dpi_scale(hwnd, 468), dpi_scale(hwnd, 22),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdChkGlobalHotkey)), nullptr, nullptr);
            SendMessageW(st->chk_global_hotkey, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);
            SendMessageW(st->chk_global_hotkey, BM_SETCHECK, cfg.enable_global_hotkey ? BST_CHECKED : BST_UNCHECKED, 0);

            st->edit_hotkey = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", L"",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_READONLY | ES_CENTER,
                dpi_scale(hwnd, 40), dpi_scale(hwnd, 162), dpi_scale(hwnd, 200), dpi_scale(hwnd, 26),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdEditHotkey)), nullptr, nullptr);
            SendMessageW(st->edit_hotkey, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);
            SetWindowSubclass(
                st->edit_hotkey,
                hotkey_edit_subclass_proc,
                kHotkeySubclassId,
                reinterpret_cast<DWORD_PTR>(st));

            st->btn_record_hotkey = CreateWindowW(
                L"BUTTON", L"Đổi phím tắt",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                dpi_scale(hwnd, 248), dpi_scale(hwnd, 162), dpi_scale(hwnd, 108), dpi_scale(hwnd, 26),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnRecordHotkey)), nullptr, nullptr);
            SendMessageW(st->btn_record_hotkey, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            st->btn_reset_hotkey = CreateWindowW(
                L"BUTTON", L"Mặc định",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                dpi_scale(hwnd, 364), dpi_scale(hwnd, 162), dpi_scale(hwnd, 86), dpi_scale(hwnd, 26),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnResetHotkey)), nullptr, nullptr);
            SendMessageW(st->btn_reset_hotkey, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);
            refresh_hotkey_display(st);

            if (st->hotkey_conflict && cfg.enable_global_hotkey) {
                const std::wstring note =
                    L"Lưu ý: " + format_hotkey_label(cfg.hotkey_modifiers, cfg.hotkey_vk) +
                    L" đang được ứng dụng khác sử dụng.";
                st->lbl_hotkey_note = CreateWindowW(
                    L"STATIC", note.c_str(),
                    WS_CHILD | WS_VISIBLE,
                    dpi_scale(hwnd, 40), dpi_scale(hwnd, 190), dpi_scale(hwnd, 448), dpi_scale(hwnd, 16),
                    hwnd, nullptr, nullptr, nullptr);
                SendMessageW(st->lbl_hotkey_note, WM_SETFONT, reinterpret_cast<WPARAM>(st->note_font), TRUE);
            }

            st->chk_auto_check_updates = CreateWindowW(
                L"BUTTON", L"Tự động kiểm tra cập nhật (mỗi 12 giờ)",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 208), dpi_scale(hwnd, 468), dpi_scale(hwnd, 22),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdChkAutoCheckUpdates)), nullptr, nullptr);
            SendMessageW(st->chk_auto_check_updates, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);
            SendMessageW(
                st->chk_auto_check_updates,
                BM_SETCHECK,
                cfg.auto_check_updates ? BST_CHECKED : BST_UNCHECKED,
                0);

            st->lbl_upd_title = CreateWindowW(
                L"STATIC", L"Cập nhật ứng dụng",
                WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
                dpi_scale(hwnd, 46), dpi_scale(hwnd, 244), dpi_scale(hwnd, 430), dpi_scale(hwnd, 20),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(st->lbl_upd_title, WM_SETFONT, reinterpret_cast<WPARAM>(st->title_font), TRUE);

            st->lbl_upd_status = CreateWindowW(
                L"STATIC", L"",
                WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
                dpi_scale(hwnd, 32), dpi_scale(hwnd, 266), dpi_scale(hwnd, 446), dpi_scale(hwnd, 36),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(st->lbl_upd_status, WM_SETFONT, reinterpret_cast<WPARAM>(st->note_font), TRUE);

            st->progress_upd = CreateWindowExW(
                0, PROGRESS_CLASSW, nullptr,
                WS_CHILD | PBS_SMOOTH,
                dpi_scale(hwnd, 32), dpi_scale(hwnd, 314), dpi_scale(hwnd, 294), dpi_scale(hwnd, 12),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(st->progress_upd, PBM_SETRANGE, 0, MAKELPARAM(0, 100));

            st->btn_upd_action = CreateWindowW(
                L"BUTTON", L"Kiểm tra cập nhật",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                dpi_scale(hwnd, 336), dpi_scale(hwnd, 306), dpi_scale(hwnd, 142), dpi_scale(hwnd, 28),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnUpdateAction)), nullptr, nullptr);
            SendMessageW(st->btn_upd_action, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            HWND lbl_dev = CreateWindowW(
                L"STATIC", L"Thiết bị đã ghép nối tin cậy:",
                WS_CHILD | WS_VISIBLE,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 352), dpi_scale(hwnd, 468), dpi_scale(hwnd, 20),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(lbl_dev, WM_SETFONT, reinterpret_cast<WPARAM>(st->title_font), TRUE);

            st->list_devices = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 376), dpi_scale(hwnd, 468), dpi_scale(hwnd, 80),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdListDevices)), nullptr, nullptr);
            SendMessageW(st->list_devices, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            HWND btn_revoke = CreateWindowW(
                L"BUTTON", L"Ngắt ghép nối thiết bị đã chọn",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 462), dpi_scale(hwnd, 250), dpi_scale(hwnd, 28),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnRevoke)), nullptr, nullptr);
            SendMessageW(btn_revoke, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            const auto fw = clipqs::discovery::query_windows_firewall_rule_status();
            const std::string fw_text =
                fw.enabled
                    ? "Tường lửa Windows: " + fw.summary
                    : "Tường lửa Windows: " + fw.summary +
                          " (Nếu điện thoại không kết nối được, hãy cài lại bằng quyền Quản trị hoặc chấp nhận hộp thoại Windows Firewall).";
            HWND lbl_fw = CreateWindowW(
                L"STATIC", to_wide(fw_text).c_str(),
                WS_CHILD | WS_VISIBLE,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 496), dpi_scale(hwnd, 468), dpi_scale(hwnd, 38),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(lbl_fw, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            HWND btn_about = CreateWindowW(
                L"BUTTON", L"Giới thiệu…",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 542), dpi_scale(hwnd, 110), dpi_scale(hwnd, 32),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnAbout)), nullptr, nullptr);
            SendMessageW(btn_about, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            HWND btn_save = CreateWindowW(
                L"BUTTON", L"Lưu thay đổi",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                dpi_scale(hwnd, 262), dpi_scale(hwnd, 542), dpi_scale(hwnd, 126), dpi_scale(hwnd, 32),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnSave)), nullptr, nullptr);
            SendMessageW(btn_save, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            HWND btn_cancel = CreateWindowW(
                L"BUTTON", L"Đóng",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                dpi_scale(hwnd, 398), dpi_scale(hwnd, 542), dpi_scale(hwnd, 90), dpi_scale(hwnd, 32),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnCancel)), nullptr, nullptr);
            SendMessageW(btn_cancel, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            st->controller->set_update_ui_hwnd(hwnd);
            refresh_device_list(st);
            refresh_update_section(st);
            return 0;
        }
        case WM_DRAWITEM: {
            const auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
            if (st && dis && wp == kIdBtnSave) {
                const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
                const bool pressed = (dis->itemState & ODS_SELECTED) != 0;
                const bool focused = (dis->itemState & ODS_FOCUS) != 0;
                RECT rc = dis->rcItem;
                UINT flags = DFCS_BUTTONPUSH | (pressed ? DFCS_PUSHED : 0) | (disabled ? DFCS_INACTIVE : 0);
                DrawFrameControl(dis->hDC, &rc, DFC_BUTTON, flags);
                if (pressed) {
                    OffsetRect(&rc, 1, 1);
                }
                SetBkMode(dis->hDC, TRANSPARENT);
                SetTextColor(dis->hDC, disabled ? GetSysColor(COLOR_GRAYTEXT) : GetSysColor(COLOR_BTNTEXT));
                HFONT old_f = static_cast<HFONT>(SelectObject(dis->hDC, st->body_font));
                const wchar_t* label = L"Lưu thay đổi";
                RECT calc_rc = {0, 0, 0, 0};
                DrawTextW(dis->hDC, label, -1, &calc_rc, DT_CALCRECT | DT_SINGLELINE);
                const int text_w = calc_rc.right - calc_rc.left;
                const int icon_sz = st->save_icon ? dpi_scale(hwnd, 16) : 0;
                const int gap = st->save_icon ? dpi_scale(hwnd, 6) : 0;
                const int total_w = icon_sz + gap + text_w;
                const int btn_w = rc.right - rc.left;
                const int btn_h = rc.bottom - rc.top;
                const int start_x = rc.left + (std::max)(0, (btn_w - total_w) / 2);
                if (st->save_icon) {
                    const int icon_y = rc.top + (std::max)(0, (btn_h - icon_sz) / 2);
                    DrawIconEx(dis->hDC, start_x, icon_y, st->save_icon, icon_sz, icon_sz, 0, nullptr, DI_NORMAL);
                }
                RECT txt_rc = {start_x + icon_sz + gap, rc.top, start_x + total_w + 2, rc.bottom};
                DrawTextW(dis->hDC, label, -1, &txt_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
                SelectObject(dis->hDC, old_f);
                if (focused) {
                    RECT focus_rc = dis->rcItem;
                    InflateRect(&focus_rc, -3, -3);
                    DrawFocusRect(dis->hDC, &focus_rc);
                }
                return TRUE;
            }
            break;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            if (st && st->brush_upd_card) {
                RECT card = {
                    dpi_scale(hwnd, 20), dpi_scale(hwnd, 236),
                    dpi_scale(hwnd, 488), dpi_scale(hwnd, 344)};
                HBRUSH bd = CreateSolidBrush(st->upd_has_available ? kColorUpdateAmber : RGB(0xCB, 0xD5, 0xE1));
                FillRect(hdc, &card, st->brush_upd_card);
                FrameRect(hdc, &card, bd);
                DeleteObject(bd);
                draw_amber_dot(
                    hdc,
                    dpi_scale(hwnd, 30),
                    dpi_scale(hwnd, 249),
                    dpi_scale(hwnd, 10),
                    st->upd_has_available ? kColorUpdateAmber : RGB(0x9A, 0xA5, 0xB1),
                    RGB(0xF8, 0xFA, 0xFC));
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_APP_UPDATE_STATE_CHANGED:
            if (st) {
                refresh_update_section(st);
                const auto u = st->controller->update_state_snapshot();
                if (u.phase == UpdateUiPhase::Verified) {
                    DestroyWindow(hwnd);
                }
            }
            return 0;
        case WM_COMMAND:
            if (!st) break;
            if (LOWORD(wp) == kIdBtnRevoke) {
                const int idx = static_cast<int>(SendMessageW(st->list_devices, LB_GETCURSEL, 0, 0));
                if (idx >= 0 && static_cast<std::size_t>(idx) < st->devices.size()) {
                    const auto& target = st->devices[static_cast<std::size_t>(idx)];
                    const int ans = MessageBoxW(
                        hwnd,
                        to_wide("Ngắt ghép nối thiết bị '" + target.device_name + "'? Điện thoại sẽ phải quét QR lại nếu muốn kết nối.").c_str(),
                        L"Xác nhận ngắt ghép nối",
                        MB_YESNO | MB_ICONWARNING);
                    if (ans == IDYES) {
                        std::string err;
                        st->controller->coordinator().revoke_device_and_disconnect(target.device_id, err);
                        refresh_device_list(st);
                    }
                }
            } else if (LOWORD(wp) == kIdBtnRecordHotkey) {
                st->capturing_hotkey = !st->capturing_hotkey;
                refresh_hotkey_display(st);
                if (st->capturing_hotkey) {
                    SetFocus(st->edit_hotkey);
                }
            } else if (LOWORD(wp) == kIdBtnResetHotkey) {
                st->capturing_hotkey = false;
                st->pending_hotkey_mods = MOD_CONTROL | MOD_ALT;
                st->pending_hotkey_vk = '8';
                refresh_hotkey_display(st);
            } else if (LOWORD(wp) == kIdBtnUpdateAction) {
                const auto u = st->controller->update_state_snapshot();
                if (u.phase == UpdateUiPhase::Downloading) {
                    st->controller->cancel_update_download();
                } else if (u.available_info.has_value()) {
                    st->controller->start_update_download();
                } else {
                    st->controller->trigger_manual_update_check();
                }
            } else if (LOWORD(wp) == kIdBtnSave) {
                auto cfg = st->controller->get_settings();
                cfg.start_with_windows = (SendMessageW(st->chk_autostart, BM_GETCHECK, 0, 0) == BST_CHECKED);
                cfg.minimize_to_tray = (SendMessageW(st->chk_min_tray, BM_GETCHECK, 0, 0) == BST_CHECKED);
                cfg.require_receive_confirmation = (SendMessageW(st->chk_confirm_recv, BM_GETCHECK, 0, 0) == BST_CHECKED);
                cfg.enable_global_hotkey = (SendMessageW(st->chk_global_hotkey, BM_GETCHECK, 0, 0) == BST_CHECKED);
                cfg.auto_check_updates = (SendMessageW(st->chk_auto_check_updates, BM_GETCHECK, 0, 0) == BST_CHECKED);
                cfg.hotkey_modifiers = st->pending_hotkey_mods;
                cfg.hotkey_vk = st->pending_hotkey_vk;
                std::string err;
                if (!st->controller->apply_settings(cfg, err)) {
                    MessageBoxW(hwnd, to_wide("Không thể lưu cài đặt: " + err).c_str(), L"Lỗi", MB_OK | MB_ICONERROR);
                    return 0;
                }
                st->saved = true;
                DestroyWindow(hwnd);
            } else if (LOWORD(wp) == kIdBtnAbout) {
                show_about_modal(hwnd, st->hinst, *st->controller);
            } else if (LOWORD(wp) == kIdBtnCancel) {
                DestroyWindow(hwnd);
            }
            return 0;
        case WM_CTLCOLORSTATIC: {
            if (st) {
                HDC hdc = reinterpret_cast<HDC>(wp);
                HWND ctrl = reinterpret_cast<HWND>(lp);
                if (ctrl == st->lbl_min_tray_note) {
                    SetBkMode(hdc, TRANSPARENT);
                    SetTextColor(hdc, kColorTextMuted);
                    return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
                }
                if (st->lbl_hotkey_note && ctrl == st->lbl_hotkey_note) {
                    SetBkMode(hdc, TRANSPARENT);
                    SetTextColor(hdc, RGB(0xB4, 0x53, 0x09));
                    return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
                }
                if (ctrl == st->lbl_upd_title || ctrl == st->lbl_upd_status) {
                    SetBkMode(hdc, TRANSPARENT);
                    SetTextColor(hdc, ctrl == st->lbl_upd_title ? kColorSlateDark : kColorTextMuted);
                    return reinterpret_cast<LRESULT>(st->brush_upd_card);
                }
            }
            break;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (st) {
                st->controller->set_update_ui_hwnd(nullptr);
                if (st->title_font) DeleteObject(st->title_font);
                if (st->body_font) DeleteObject(st->body_font);
                if (st->note_font) DeleteObject(st->note_font);
                if (st->brush_upd_card) DeleteObject(st->brush_upd_card);
                if (st->save_icon) DestroyIcon(st->save_icon);
                st->open = false;
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void register_class_once(HINSTANCE hinst) {
    static bool registered = false;
    if (registered) return;
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = settings_wnd_proc;
    wc.hInstance = hinst;
    wc.hIcon = LoadIconW(hinst, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = L"ClipQS_SettingsDialog";
    RegisterClassExW(&wc);
    registered = true;
}

}  // namespace

bool show_settings_dialog(
    HWND parent,
    HINSTANCE hinst,
    AppController& controller,
    bool hotkey_conflict) {
    register_class_once(hinst);
    SettingsDialogState st;
    st.controller = &controller;
    st.hinst = hinst;
    st.hotkey_conflict = hotkey_conflict;

    const int w = dpi_scale(parent, 520);
    const int h = dpi_scale(parent, 632);
    RECT pr = {};
    GetWindowRect(parent, &pr);
    const int x = pr.left + (std::max)(0L, ((pr.right - pr.left) - w) / 2);
    const int y = pr.top + (std::max)(0L, ((pr.bottom - pr.top) - h) / 2);

    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        L"ClipQS_SettingsDialog",
        L"Cài đặt — Clipboard Quick Send",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, w, h,
        parent, nullptr, hinst, &st);
    if (!dlg) {
        return false;
    }

    EnableWindow(parent, FALSE);
    MSG msg;
    while (st.open && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (st.capturing_hotkey &&
            (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN ||
             msg.message == WM_KEYUP || msg.message == WM_SYSKEYUP ||
             msg.message == WM_CHAR || msg.message == WM_SYSCHAR)) {
            if (msg.hwnd != st.edit_hotkey) {
                msg.hwnd = st.edit_hotkey;
            }
            DispatchMessageW(&msg);
            continue;
        }
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    EnableWindow(parent, TRUE);
    SetForegroundWindow(parent);
    return st.saved;
}

}  // namespace clipqs::ui
