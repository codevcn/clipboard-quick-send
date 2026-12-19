#include "ui/pairing_dialog.hpp"

#include "resource.h"
#include "ui/win_ui_helpers.hpp"

#include <qrcodegen.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace clipqs::ui {
namespace {

constexpr int kIdBtnRefresh = 1001;
constexpr int kIdBtnCopyManual = 1002;
constexpr int kIdBtnClose = 1003;
constexpr UINT_PTR kTimerCountdown = 1;

struct PairingDialogState {
    AppController* controller = nullptr;
    HWND hwnd = nullptr;
    HWND parent = nullptr;
    HFONT title_font = nullptr;
    HFONT body_font = nullptr;
    HFONT mono_font = nullptr;
    HWND lbl_info = nullptr;
    HWND lbl_countdown = nullptr;
    HWND edit_manual = nullptr;
    std::string qr_json;
    std::string pairing_token;
    std::string manual_clipboard_text;
    std::int64_t expires_at_ms = 0;
    std::vector<int> qr_modules;
    int qr_size = 0;
    bool open = true;
    bool expired_cancelled = false;
};

void regenerate_qr(PairingDialogState* st) {
    if (!st || !st->controller) {
        return;
    }
    std::vector<std::string> endpoints;
    st->qr_json = st->controller->start_new_pairing_session_json(
        st->pairing_token,
        st->expires_at_ms,
        endpoints);

    st->qr_modules.clear();
    st->qr_size = 0;
    st->expired_cancelled = false;
    if (!st->qr_json.empty()) {
        const auto qr = qrcodegen::QrCode::encodeText(
            st->qr_json.c_str(), qrcodegen::QrCode::Ecc::LOW);
        st->qr_size = qr.getSize();
        st->qr_modules.resize(static_cast<std::size_t>(st->qr_size * st->qr_size));
        for (int y = 0; y < st->qr_size; ++y) {
            for (int x = 0; x < st->qr_size; ++x) {
                st->qr_modules[static_cast<std::size_t>(y * st->qr_size + x)] =
                    qr.getModule(x, y) ? 1 : 0;
            }
        }
    }

    const auto id = st->controller->identity();
    std::string ip_list;
    for (std::size_t i = 0; i < endpoints.size(); ++i) {
        if (i > 0) ip_list += ", ";
        ip_list += endpoints[i];
    }
    if (ip_list.empty()) {
        ip_list = "(Không phát hiện LAN IPv4)";
    }

    std::string manual_text;
    manual_text += "IP LAN: " + ip_list + "\r\n";
    manual_text += "Cổng TLS: " + std::to_string(st->controller->bound_port()) + "\r\n";
    if (id.has_value()) {
        manual_text += "Server ID: " + id->server_id + "\r\n";
        manual_text += "Server Host: " + id->server_host + "\r\n";
        manual_text += "SHA-256 (64 hex):\r\n" + id->cert_sha256_hex + "\r\n";
    }
    manual_text += "Mã ghép nối (1 lần): " + st->pairing_token;
    st->manual_clipboard_text = manual_text;
    SetWindowTextW(st->edit_manual, to_wide(manual_text).c_str());

    const RECT rc = {dpi_scale(st->hwnd, 20), dpi_scale(st->hwnd, 48),
                     dpi_scale(st->hwnd, 276), dpi_scale(st->hwnd, 304)};
    InvalidateRect(st->hwnd, &rc, TRUE);
}

void update_countdown(PairingDialogState* st) {
    if (!st || !st->lbl_countdown) {
        return;
    }
    const std::int64_t rem_ms = st->expires_at_ms - clipqs::security::now_unix_ms();
    if (rem_ms <= 0) {
        SetWindowTextW(st->lbl_countdown, L"Mã QR đã hết hạn — bấm 'Tạo mã mới'");
        if (!st->expired_cancelled) {
            st->expired_cancelled = true;
            st->controller->cancel_pairing_session();
        }
        return;
    }
    const int secs = static_cast<int>((rem_ms + 999) / 1000);
    const std::wstring w = L"Hiệu lực còn: " + std::to_wstring(secs) + L" giây (chỉ dùng 1 lần)";
    SetWindowTextW(st->lbl_countdown, w.c_str());
}

void paint_qr(PairingDialogState* st, HDC hdc) {
    const int left = dpi_scale(st->hwnd, 20);
    const int top = dpi_scale(st->hwnd, 48);
    const int box_px = dpi_scale(st->hwnd, 250);

    HBRUSH white_br = CreateSolidBrush(RGB(255, 255, 255));
    HBRUSH border_br = CreateSolidBrush(RGB(0xCB, 0xD5, 0xE1));
    RECT frame = {left, top, left + box_px, top + box_px};
    FillRect(hdc, &frame, white_br);
    FrameRect(hdc, &frame, border_br);
    DeleteObject(border_br);
    DeleteObject(white_br);

    if (st->qr_size <= 0 || st->qr_modules.empty()) {
        return;
    }

    const int quiet = 3;
    const int total_cells = st->qr_size + quiet * 2;
    const int cell = (std::max)(2, box_px / total_cells);
    const int grid_px = cell * st->qr_size;
    const int off_x = left + (box_px - grid_px) / 2;
    const int off_y = top + (box_px - grid_px) / 2;

    HBRUSH dark_br = CreateSolidBrush(kColorSlateDark);
    for (int y = 0; y < st->qr_size; ++y) {
        for (int x = 0; x < st->qr_size; ++x) {
            if (st->qr_modules[static_cast<std::size_t>(y * st->qr_size + x)] != 0) {
                RECT cell_rc = {
                    off_x + x * cell,
                    off_y + y * cell,
                    off_x + (x + 1) * cell,
                    off_y + (y + 1) * cell};
                FillRect(hdc, &cell_rc, dark_br);
            }
        }
    }
    DeleteObject(dark_br);
}

LRESULT CALLBACK pairing_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<PairingDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            st = static_cast<PairingDialogState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            st->hwnd = hwnd;
            st->title_font = create_ui_font(hwnd, 11, FW_SEMIBOLD);
            st->body_font = create_ui_font(hwnd, 9, FW_NORMAL);
            st->mono_font = create_ui_font(hwnd, 8, FW_NORMAL);

            HWND hdr = CreateWindowW(
                L"STATIC",
                L"Mở ứng dụng Clipboard Quick Send trên điện thoại và quét mã QR:",
                WS_CHILD | WS_VISIBLE,
                dpi_scale(hwnd, 20), dpi_scale(hwnd, 16), dpi_scale(hwnd, 520), dpi_scale(hwnd, 22),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(hdr, WM_SETFONT, reinterpret_cast<WPARAM>(st->title_font), TRUE);

            st->lbl_countdown = CreateWindowW(
                L"STATIC", L"",
                WS_CHILD | WS_VISIBLE,
                dpi_scale(hwnd, 290), dpi_scale(hwnd, 52), dpi_scale(hwnd, 260), dpi_scale(hwnd, 22),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(st->lbl_countdown, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            HWND lbl_fb = CreateWindowW(
                L"STATIC", L"Thông tin kết nối thủ công (khi không dùng được camera):",
                WS_CHILD | WS_VISIBLE,
                dpi_scale(hwnd, 290), dpi_scale(hwnd, 86), dpi_scale(hwnd, 270), dpi_scale(hwnd, 32),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(lbl_fb, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            st->edit_manual = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", L"",
                WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL,
                dpi_scale(hwnd, 290), dpi_scale(hwnd, 122), dpi_scale(hwnd, 275), dpi_scale(hwnd, 158),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(st->edit_manual, WM_SETFONT, reinterpret_cast<WPARAM>(st->mono_font), TRUE);

            HWND btn_copy = CreateWindowW(
                L"BUTTON", L"Sao chép",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                dpi_scale(hwnd, 290), dpi_scale(hwnd, 292), dpi_scale(hwnd, 86), dpi_scale(hwnd, 32),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnCopyManual)), nullptr, nullptr);
            SendMessageW(btn_copy, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            HWND btn_refresh = CreateWindowW(
                L"BUTTON", L"Tạo mã mới",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                dpi_scale(hwnd, 384), dpi_scale(hwnd, 292), dpi_scale(hwnd, 98), dpi_scale(hwnd, 32),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnRefresh)), nullptr, nullptr);
            SendMessageW(btn_refresh, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            HWND btn_close = CreateWindowW(
                L"BUTTON", L"Đóng",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                dpi_scale(hwnd, 490), dpi_scale(hwnd, 292), dpi_scale(hwnd, 75), dpi_scale(hwnd, 32),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnClose)), nullptr, nullptr);
            SendMessageW(btn_close, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            regenerate_qr(st);
            update_countdown(st);
            SetTimer(hwnd, kTimerCountdown, 1000, nullptr);
            return 0;
        }
        case WM_TIMER:
            if (st && wp == kTimerCountdown) {
                update_countdown(st);
                if (!st->controller->trust_store().current_pairing_snapshot().has_value() &&
                    st->controller->trust_store().list_devices().size() > 0) {
                    // Notice pairing may have just completed cleanly when user approved!
                }
            }
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            if (st) {
                paint_qr(st, hdc);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_COMMAND:
            if (st && LOWORD(wp) == kIdBtnCopyManual) {
                if (!st->manual_clipboard_text.empty() && st->controller) {
                    const auto res = st->controller->clipboard_bridge().apply_text(st->manual_clipboard_text);
                    if (res.ok && st->lbl_countdown) {
                        SetWindowTextW(st->lbl_countdown, L"Đã sao chép thông số (SHA-256 đủ 64 ký tự) vào Clipboard");
                    }
                }
            } else if (st && LOWORD(wp) == kIdBtnRefresh) {
                regenerate_qr(st);
                update_countdown(st);
            } else if (st && LOWORD(wp) == kIdBtnClose) {
                DestroyWindow(hwnd);
            }
            return 0;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd, kTimerCountdown);
            if (st) {
                if (st->controller) {
                    st->controller->cancel_pairing_session();
                }
                if (st->title_font) DeleteObject(st->title_font);
                if (st->body_font) DeleteObject(st->body_font);
                if (st->mono_font) DeleteObject(st->mono_font);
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
    wc.lpfnWndProc = pairing_wnd_proc;
    wc.hInstance = hinst;
    wc.hIcon = LoadIconW(hinst, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = L"ClipQS_PairingDialog";
    RegisterClassExW(&wc);
    registered = true;
}

}  // namespace

void show_pairing_dialog(HWND parent, HINSTANCE hinst, AppController& controller) {
    register_class_once(hinst);
    PairingDialogState st;
    st.controller = &controller;
    st.parent = parent;

    const int w = dpi_scale(parent, 600);
    const int h = dpi_scale(parent, 385);
    RECT pr = {};
    GetWindowRect(parent, &pr);
    const int x = pr.left + (std::max)(0L, ((pr.right - pr.left) - w) / 2);
    const int y = pr.top + (std::max)(0L, ((pr.bottom - pr.top) - h) / 2);

    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        L"ClipQS_PairingDialog",
        L"Ghép nối điện thoại — Clipboard Quick Send",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, w, h,
        parent, nullptr, hinst, &st);
    if (!dlg) {
        return;
    }

    EnableWindow(parent, FALSE);
    MSG msg;
    while (st.open && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.hwnd == parent && msg.message == WM_APP_PAIR_APPROVAL_REQ) {
            SendMessageW(parent, msg.message, msg.wParam, msg.lParam);
            continue;
        }
        if (msg.hwnd == parent && msg.message == WM_APP_PAIR_COMPLETED) {
            SendMessageW(parent, msg.message, msg.wParam, msg.lParam);
            if (msg.wParam == 1 && IsWindow(dlg)) {
                DestroyWindow(dlg);
            }
            continue;
        }
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    EnableWindow(parent, TRUE);
    SetForegroundWindow(parent);
}

}  // namespace clipqs::ui
