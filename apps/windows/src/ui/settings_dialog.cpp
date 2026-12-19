#include "ui/settings_dialog.hpp"

#include "discovery/network_utils.hpp"
#include "resource.h"
#include "ui/win_ui_helpers.hpp"

#include <algorithm>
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

struct SettingsDialogState {
    AppController* controller = nullptr;
    HWND hwnd = nullptr;
    HWND chk_autostart = nullptr;
    HWND chk_min_tray = nullptr;
    HWND chk_confirm_recv = nullptr;
    HWND list_devices = nullptr;
    HFONT title_font = nullptr;
    HFONT body_font = nullptr;
    std::vector<clipqs::security::TrustedDevice> devices;
    bool open = true;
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

            const auto cfg = st->controller->get_settings();

            HWND lbl_gen = CreateWindowW(
                L"STATIC", L"Tùy chọn ứng dụng",
                WS_CHILD | WS_VISIBLE,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 16), dpi_scale(hwnd, 420), dpi_scale(hwnd, 22),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(lbl_gen, WM_SETFONT, reinterpret_cast<WPARAM>(st->title_font), TRUE);

            st->chk_autostart = CreateWindowW(
                L"BUTTON", L"Khởi động cùng Windows (tùy chọn)",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 44), dpi_scale(hwnd, 440), dpi_scale(hwnd, 24),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdChkAutoStart)), nullptr, nullptr);
            SendMessageW(st->chk_autostart, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);
            SendMessageW(st->chk_autostart, BM_SETCHECK, cfg.start_with_windows ? BST_CHECKED : BST_UNCHECKED, 0);

            st->chk_min_tray = CreateWindowW(
                L"BUTTON", L"Thu nhỏ xuống khay hệ thống khi bấm nút đóng [X]",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 72), dpi_scale(hwnd, 440), dpi_scale(hwnd, 24),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdChkMinToTray)), nullptr, nullptr);
            SendMessageW(st->chk_min_tray, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);
            SendMessageW(st->chk_min_tray, BM_SETCHECK, cfg.minimize_to_tray ? BST_CHECKED : BST_UNCHECKED, 0);

            st->chk_confirm_recv = CreateWindowW(
                L"BUTTON", L"Hỏi xác nhận trước khi ghi đè clipboard máy tính",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 100), dpi_scale(hwnd, 440), dpi_scale(hwnd, 24),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdChkConfirmRecv)), nullptr, nullptr);
            SendMessageW(st->chk_confirm_recv, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);
            SendMessageW(st->chk_confirm_recv, BM_SETCHECK, cfg.require_receive_confirmation ? BST_CHECKED : BST_UNCHECKED, 0);

            HWND lbl_dev = CreateWindowW(
                L"STATIC", L"Thiết bị đã ghép nối tin cậy:",
                WS_CHILD | WS_VISIBLE,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 138), dpi_scale(hwnd, 440), dpi_scale(hwnd, 22),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(lbl_dev, WM_SETFONT, reinterpret_cast<WPARAM>(st->title_font), TRUE);

            st->list_devices = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 166), dpi_scale(hwnd, 440), dpi_scale(hwnd, 108),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdListDevices)), nullptr, nullptr);
            SendMessageW(st->list_devices, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            HWND btn_revoke = CreateWindowW(
                L"BUTTON", L"Ngắt ghép nối thiết bị đã chọn",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 282), dpi_scale(hwnd, 240), dpi_scale(hwnd, 30),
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
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 320), dpi_scale(hwnd, 440), dpi_scale(hwnd, 44),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(lbl_fw, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            HWND btn_save = CreateWindowW(
                L"BUTTON", L"Lưu thay đổi",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                dpi_scale(hwnd, 250), dpi_scale(hwnd, 374), dpi_scale(hwnd, 110), dpi_scale(hwnd, 32),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnSave)), nullptr, nullptr);
            SendMessageW(btn_save, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            HWND btn_cancel = CreateWindowW(
                L"BUTTON", L"Đóng",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                dpi_scale(hwnd, 370), dpi_scale(hwnd, 374), dpi_scale(hwnd, 90), dpi_scale(hwnd, 32),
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
                std::string err;
                if (!st->controller->apply_settings(cfg, err)) {
                    MessageBoxW(hwnd, to_wide("Không thể lưu cài đặt: " + err).c_str(), L"Lỗi", MB_OK | MB_ICONERROR);
                    return 0;
                }
                DestroyWindow(hwnd);
            } else if (LOWORD(wp) == kIdBtnCancel) {
                DestroyWindow(hwnd);
            }
            return 0;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (st) {
                if (st->title_font) DeleteObject(st->title_font);
                if (st->body_font) DeleteObject(st->body_font);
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

void show_settings_dialog(HWND parent, HINSTANCE hinst, AppController& controller) {
    register_class_once(hinst);
    SettingsDialogState st;
    st.controller = &controller;

    const int w = dpi_scale(parent, 496);
    const int h = dpi_scale(parent, 462);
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
        return;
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
}

}  // namespace clipqs::ui
