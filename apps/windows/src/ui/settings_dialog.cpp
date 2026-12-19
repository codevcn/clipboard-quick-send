#include "ui/settings_dialog.hpp"

#include "discovery/network_utils.hpp"
#include "app_version.h"
#include "resource.h"
#include "ui/win_ui_helpers.hpp"

#include <shellapi.h>

#include <algorithm>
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
                dpi_scale(hwnd, 44), dpi_scale(hwnd, 44), LR_DEFAULTCOLOR));

            HWND lbl_name = CreateWindowW(
                L"STATIC", L"Clipboard Quick Send",
                WS_CHILD | WS_VISIBLE,
                dpi_scale(hwnd, 78), dpi_scale(hwnd, 18), dpi_scale(hwnd, 360), dpi_scale(hwnd, 26),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(lbl_name, WM_SETFONT, reinterpret_cast<WPARAM>(st->title_font), TRUE);

            const std::wstring ver_text = to_wide("Phiên bản " + std::string(CLIPQS_VERSION_STR) + " (Windows x64)");
            st->lbl_version = CreateWindowW(
                L"STATIC", ver_text.c_str(),
                WS_CHILD | WS_VISIBLE,
                dpi_scale(hwnd, 78), dpi_scale(hwnd, 45), dpi_scale(hwnd, 360), dpi_scale(hwnd, 20),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(st->lbl_version, WM_SETFONT, reinterpret_cast<WPARAM>(st->ver_font), TRUE);

            HWND lbl_desc = CreateWindowW(
                L"STATIC",
                L"Cầu nối truyền nhanh văn bản & ảnh giữa Windows và Android qua mạng nội bộ (LAN). Mã hóa TLS, chỉ hoạt động khi bạn bấm nút — không theo dõi clipboard nền, không qua cloud và không lưu lịch sử.",
                WS_CHILD | WS_VISIBLE,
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
                WS_CHILD | WS_VISIBLE,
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
            if (st && st->logo_icon) {
                DrawIconEx(
                    hdc,
                    dpi_scale(hwnd, 22), dpi_scale(hwnd, 18),
                    st->logo_icon,
                    dpi_scale(hwnd, 44), dpi_scale(hwnd, 44),
                    0, nullptr, DI_NORMAL);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CTLCOLORSTATIC:
            if (st && reinterpret_cast<HWND>(lp) == st->lbl_version) {
                HDC hdc = reinterpret_cast<HDC>(wp);
                SetBkMode(hdc, TRANSPARENT);
                SetTextColor(hdc, kColorTeal);
                return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
            }
            break;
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
    HWND lbl_hotkey_note = nullptr;
    HWND list_devices = nullptr;
    HFONT title_font = nullptr;
    HFONT body_font = nullptr;
    HFONT note_font = nullptr;
    bool hotkey_conflict = false;
    std::vector<clipqs::security::TrustedDevice> devices;
    bool open = true;
    bool saved = false;
};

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

            const auto cfg = st->controller->get_settings();

            HWND lbl_gen = CreateWindowW(
                L"STATIC", L"Tùy chọn ứng dụng",
                WS_CHILD | WS_VISIBLE,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 16), dpi_scale(hwnd, 468), dpi_scale(hwnd, 22),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(lbl_gen, WM_SETFONT, reinterpret_cast<WPARAM>(st->title_font), TRUE);

            st->chk_autostart = CreateWindowW(
                L"BUTTON", L"Khởi động cùng Windows (tùy chọn)",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 44), dpi_scale(hwnd, 468), dpi_scale(hwnd, 24),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdChkAutoStart)), nullptr, nullptr);
            SendMessageW(st->chk_autostart, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);
            SendMessageW(st->chk_autostart, BM_SETCHECK, cfg.start_with_windows ? BST_CHECKED : BST_UNCHECKED, 0);

            st->chk_min_tray = CreateWindowW(
                L"BUTTON", L"Ẩn xuống khay hệ thống khi bấm [X] (tiếp tục chờ nhận dữ liệu)",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 72), dpi_scale(hwnd, 468), dpi_scale(hwnd, 24),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdChkMinToTray)), nullptr, nullptr);
            SendMessageW(st->chk_min_tray, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);
            SendMessageW(st->chk_min_tray, BM_SETCHECK, cfg.minimize_to_tray ? BST_CHECKED : BST_UNCHECKED, 0);

            st->lbl_min_tray_note = CreateWindowW(
                L"STATIC", L"Không theo dõi clipboard; thoát hẳn từ icon khay hệ thống.",
                WS_CHILD | WS_VISIBLE,
                dpi_scale(hwnd, 40), dpi_scale(hwnd, 95), dpi_scale(hwnd, 448), dpi_scale(hwnd, 18),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(st->lbl_min_tray_note, WM_SETFONT, reinterpret_cast<WPARAM>(st->note_font), TRUE);

            st->chk_confirm_recv = CreateWindowW(
                L"BUTTON", L"Hỏi xác nhận trước khi ghi đè clipboard máy tính",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 118), dpi_scale(hwnd, 468), dpi_scale(hwnd, 24),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdChkConfirmRecv)), nullptr, nullptr);
            SendMessageW(st->chk_confirm_recv, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);
            SendMessageW(st->chk_confirm_recv, BM_SETCHECK, cfg.require_receive_confirmation ? BST_CHECKED : BST_UNCHECKED, 0);

            st->chk_global_hotkey = CreateWindowW(
                L"BUTTON", L"Bật phím tắt nhanh Ctrl+Alt+8 để mở ứng dụng",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 146), dpi_scale(hwnd, 468), dpi_scale(hwnd, 24),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdChkGlobalHotkey)), nullptr, nullptr);
            SendMessageW(st->chk_global_hotkey, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);
            SendMessageW(st->chk_global_hotkey, BM_SETCHECK, cfg.enable_global_hotkey ? BST_CHECKED : BST_UNCHECKED, 0);

            if (st->hotkey_conflict && cfg.enable_global_hotkey) {
                st->lbl_hotkey_note = CreateWindowW(
                    L"STATIC", L"Lưu ý: Ctrl+Alt+8 đang được ứng dụng khác sử dụng.",
                    WS_CHILD | WS_VISIBLE,
                    dpi_scale(hwnd, 40), dpi_scale(hwnd, 169), dpi_scale(hwnd, 448), dpi_scale(hwnd, 18),
                    hwnd, nullptr, nullptr, nullptr);
                SendMessageW(st->lbl_hotkey_note, WM_SETFONT, reinterpret_cast<WPARAM>(st->note_font), TRUE);
            }

            HWND lbl_dev = CreateWindowW(
                L"STATIC", L"Thiết bị đã ghép nối tin cậy:",
                WS_CHILD | WS_VISIBLE,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 194), dpi_scale(hwnd, 468), dpi_scale(hwnd, 22),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(lbl_dev, WM_SETFONT, reinterpret_cast<WPARAM>(st->title_font), TRUE);

            st->list_devices = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 220), dpi_scale(hwnd, 468), dpi_scale(hwnd, 102),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdListDevices)), nullptr, nullptr);
            SendMessageW(st->list_devices, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            HWND btn_revoke = CreateWindowW(
                L"BUTTON", L"Ngắt ghép nối thiết bị đã chọn",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 330), dpi_scale(hwnd, 250), dpi_scale(hwnd, 30),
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
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 368), dpi_scale(hwnd, 468), dpi_scale(hwnd, 46),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(lbl_fw, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            HWND btn_about = CreateWindowW(
                L"BUTTON", L"Giới thiệu…",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 424), dpi_scale(hwnd, 110), dpi_scale(hwnd, 32),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnAbout)), nullptr, nullptr);
            SendMessageW(btn_about, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            HWND btn_save = CreateWindowW(
                L"BUTTON", L"Lưu thay đổi",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                dpi_scale(hwnd, 278), dpi_scale(hwnd, 424), dpi_scale(hwnd, 110), dpi_scale(hwnd, 32),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnSave)), nullptr, nullptr);
            SendMessageW(btn_save, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            HWND btn_cancel = CreateWindowW(
                L"BUTTON", L"Đóng",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                dpi_scale(hwnd, 398), dpi_scale(hwnd, 424), dpi_scale(hwnd, 90), dpi_scale(hwnd, 32),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnCancel)), nullptr, nullptr);
            SendMessageW(btn_cancel, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            refresh_device_list(st);
            return 0;
        }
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
            } else if (LOWORD(wp) == kIdBtnSave) {
                auto cfg = st->controller->get_settings();
                cfg.start_with_windows = (SendMessageW(st->chk_autostart, BM_GETCHECK, 0, 0) == BST_CHECKED);
                cfg.minimize_to_tray = (SendMessageW(st->chk_min_tray, BM_GETCHECK, 0, 0) == BST_CHECKED);
                cfg.require_receive_confirmation = (SendMessageW(st->chk_confirm_recv, BM_GETCHECK, 0, 0) == BST_CHECKED);
                cfg.enable_global_hotkey = (SendMessageW(st->chk_global_hotkey, BM_GETCHECK, 0, 0) == BST_CHECKED);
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
            }
            break;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (st) {
                if (st->title_font) DeleteObject(st->title_font);
                if (st->body_font) DeleteObject(st->body_font);
                if (st->note_font) DeleteObject(st->note_font);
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
    const int h = dpi_scale(parent, 514);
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
