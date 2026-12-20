#include "ui/main_window.hpp"

#include "resource.h"
#include "ui/chooser_dialog.hpp"
#include "ui/pairing_dialog.hpp"
#include "ui/settings_dialog.hpp"
#include "ui/win_ui_helpers.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <imm.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace clipqs::ui {
namespace {

constexpr int kIdBtnSend = 5001;
constexpr int kIdBtnCancel = 5002;
constexpr int kIdBtnPair = 5003;
constexpr int kIdBtnSettings = 5004;
constexpr int kIdEditInput = 5005;
constexpr int kIdBtnClearInput = 5006;
constexpr int kIdBtnExit = 5007;
constexpr int kIdBtnExitFull = 5008;
constexpr int kHotkeyShowApp = 1;
constexpr UINT_PTR kInputSubclassId = 101;
constexpr UINT_PTR kPairBtnSubclassId = 102;

LRESULT CALLBACK pair_btn_subclass_proc(
    HWND hwnd,
    UINT msg,
    WPARAM wp,
    LPARAM lp,
    UINT_PTR subclass_id,
    DWORD_PTR ref_data) {
    bool* hovered = reinterpret_cast<bool*>(ref_data);
    if (hovered) {
        if (msg == WM_MOUSEMOVE) {
            if (!*hovered) {
                *hovered = true;
                TRACKMOUSEEVENT tme = {};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                TrackMouseEvent(&tme);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (msg == WM_MOUSELEAVE) {
            if (*hovered) {
                *hovered = false;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
    }
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, pair_btn_subclass_proc, subclass_id);
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

LRESULT CALLBACK input_edit_subclass_proc(
    HWND hwnd,
    UINT msg,
    WPARAM wp,
    LPARAM lp,
    UINT_PTR subclass_id,
    DWORD_PTR) {
    static bool suppress_return_char = false;
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) {
        bool composing = false;
        if (HIMC himc = ImmGetContext(hwnd)) {
            composing = (ImmGetCompositionStringW(himc, GCS_COMPSTR, nullptr, 0) > 0);
            ImmReleaseContext(hwnd, himc);
        }
        if (!composing) {
            PostMessageW(GetParent(hwnd), WM_CLOSE, 0, 0);
            return 0;
        }
    } else if (msg == WM_KEYDOWN && wp == VK_RETURN) {
        if ((lp & (1L << 30)) != 0) {
            return 0;  // Ignore key repeat
        }
        bool composing = false;
        if (HIMC himc = ImmGetContext(hwnd)) {
            composing = (ImmGetCompositionStringW(himc, GCS_COMPSTR, nullptr, 0) > 0);
            ImmReleaseContext(hwnd, himc);
        }
        if (!composing) {
            if (GetKeyState(VK_SHIFT) & 0x8000) {
                SendMessageW(hwnd, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L"\r\n"));
                return 0;
            }
            suppress_return_char = true;
            PostMessageW(
                GetParent(hwnd),
                WM_COMMAND,
                MAKEWPARAM(kIdBtnSend, BN_CLICKED),
                reinterpret_cast<LPARAM>(hwnd));
            return 0;
        }
    } else if (msg == WM_CHAR && (wp == L'\r' || wp == L'\n') && suppress_return_char) {
        suppress_return_char = false;
        return 0;
    } else if (msg == WM_SETTEXT) {
        const LRESULT r = DefSubclassProc(hwnd, msg, wp, lp);
        PostMessageW(
            GetParent(hwnd),
            WM_COMMAND,
            MAKEWPARAM(kIdEditInput, EN_CHANGE),
            reinterpret_cast<LPARAM>(hwnd));
        return r;
    } else if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, input_edit_subclass_proc, subclass_id);
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

std::string friendly_transfer_state_vi(const clipqs::transfer::TransferSnapshot& snap) {
    using S = clipqs::protocol::TransferState;
    const bool to_phone = (snap.direction == clipqs::protocol::Direction::WindowsToAndroid);
    switch (snap.state) {
        case S::Idle: return "Sẵn sàng truyền clipboard theo thao tác của bạn.";
        case S::Offered: return to_phone ? "Đang gửi yêu cầu đến điện thoại..." : "Đang nhận yêu cầu từ điện thoại...";
        case S::Accepted:
        case S::Transferring: return to_phone ? "Đang gửi dữ liệu qua LAN (TLS)..." : "Đang nhận dữ liệu từ điện thoại...";
        case S::Verifying: return "Đang kiểm tra toàn vẹn SHA-256...";
        case S::Received: return "Đã nhận đủ dữ liệu, chuẩn bị ghi Clipboard...";
        case S::AwaitingSelection: return "Đang chờ bạn xác nhận mục đưa vào Clipboard.";
        case S::Applying: return "Đang ghi vào Clipboard...";
        case S::Completed: return to_phone ? "Đã gửi xong đến điện thoại!" : "Đã nhận và đưa vào Clipboard Windows!";
        case S::Rejected: return "Bị từ chối: " + snap.error_message;
        case S::Cancelled: return "Đã hủy truyền.";
        case S::Expired: return "Quá thời hạn truyền (120 giây).";
        case S::IntegrityFailed: return "Lỗi kiểm tra toàn vẹn: " + snap.error_message;
        case S::Failed: return "Không gửi/nhận được: " + snap.error_message;
    }
    return "Trạng thái không xác định.";
}

bool is_active_transfer(clipqs::protocol::TransferState st) {
    using S = clipqs::protocol::TransferState;
    return st == S::Offered || st == S::Accepted || st == S::Transferring ||
           st == S::Verifying || st == S::Received || st == S::Applying;
}

}  // namespace

MainWindow::MainWindow(HINSTANCE hinst, AppController& controller, UINT show_msg_id)
    : hinst_(hinst), controller_(controller), show_broadcast_msg_(show_msg_id) {}

MainWindow::~MainWindow() {
    tray_.remove();
    if (font_header_) DeleteObject(font_header_);
    if (font_sub_) DeleteObject(font_sub_);
    if (font_card_title_) DeleteObject(font_card_title_);
    if (font_body_) DeleteObject(font_body_);
    if (font_btn_primary_) DeleteObject(font_btn_primary_);
    if (font_hint_bold_) DeleteObject(font_hint_bold_);
    if (brush_bg_) DeleteObject(brush_bg_);
    if (brush_card_) DeleteObject(brush_card_);
    if (header_icon_) DestroyIcon(header_icon_);
    if (send_icon_) DestroyIcon(send_icon_);
    if (qr_icon_) DestroyIcon(qr_icon_);
    if (settings_icon_) DestroyIcon(settings_icon_);
}

bool MainWindow::create(bool start_minimized) {
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = static_wnd_proc;
    wc.hInstance = hinst_;
    wc.hIcon = LoadIconW(hinst_, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.hIconSm = static_cast<HICON>(LoadImageW(
        hinst_, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kMainWindowClass;
    RegisterClassExW(&wc);

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    const int init_w = 560;
    const int init_h = 574;
    RECT work = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int x = work.left + ((work.right - work.left) - init_w) / 2;
    const int y = work.top + ((work.bottom - work.top) - init_h) / 2;

    hwnd_ = CreateWindowExW(
        0,
        kMainWindowClass,
        L"Clipboard Quick Send",
        style,
        x, y, init_w, init_h,
        nullptr,
        nullptr,
        hinst_,
        this);
    if (!hwnd_) {
        return false;
    }

    const int scaled_w = dpi_scale(hwnd_, 560);
    const int scaled_h = dpi_scale(hwnd_, 566);
    SetWindowPos(hwnd_, nullptr, x, y, scaled_w, scaled_h, SWP_NOMOVE | SWP_NOZORDER);

    // Optional Windows 11 dark titlebar harmony for the Slate header strip
    BOOL use_dark_caption = TRUE;
    DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &use_dark_caption, sizeof(use_dark_caption));

    std::string init_err;
    if (!controller_.initialize(hwnd_, init_err)) {
        MessageBoxW(
            hwnd_,
            to_wide("Không thể khởi động máy chủ TLS nội bộ:\n" + init_err).c_str(),
            L"Clipboard Quick Send",
            MB_OK | MB_ICONERROR);
        return false;
    }

    tray_.create(hwnd_, hinst_, WM_APP_TRAY_CALLBACK);
    {
        const auto cfg = controller_.get_settings();
        apply_global_hotkey(cfg.enable_global_hotkey, cfg.hotkey_modifiers, cfg.hotkey_vk);
    }
    update_connection_ui();

    if (!start_minimized) {
        ShowWindow(hwnd_, SW_SHOW);
        UpdateWindow(hwnd_);
    }
    controller_.maybe_auto_check_updates();
    return true;
}

void MainWindow::show_and_focus() {
    if (!hwnd_) return;
    if (IsIconic(hwnd_)) {
        ShowWindow(hwnd_, SW_RESTORE);
    } else {
        ShowWindow(hwnd_, SW_SHOW);
    }
    SetForegroundWindow(hwnd_);
}

LRESULT CALLBACK MainWindow::static_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    MainWindow* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<MainWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        if (self) {
            self->hwnd_ = hwnd;
        }
    }
    if (self) {
        return self->wnd_proc(msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void MainWindow::create_controls() {
    font_header_ = create_ui_font(hwnd_, 14, FW_BOLD);
    font_sub_ = create_ui_font(hwnd_, 9, FW_NORMAL);
    font_card_title_ = create_ui_font(hwnd_, 10, FW_SEMIBOLD);
    font_body_ = create_ui_font(hwnd_, 9, FW_NORMAL);
    font_btn_primary_ = create_ui_font(hwnd_, 10, FW_SEMIBOLD);
    font_hint_bold_ = create_ui_font(hwnd_, 8, FW_BOLD);
    brush_bg_ = CreateSolidBrush(kColorBgLight);
    brush_card_ = CreateSolidBrush(kColorCardBg);
    header_icon_ = static_cast<HICON>(LoadImageW(
        hinst_, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
        dpi_scale(hwnd_, 36), dpi_scale(hwnd_, 36), LR_DEFAULTCOLOR));
    send_icon_ = static_cast<HICON>(LoadImageW(
        hinst_, MAKEINTRESOURCEW(IDI_SEND_ACTION), IMAGE_ICON,
        dpi_scale(hwnd_, 18), dpi_scale(hwnd_, 18), LR_DEFAULTCOLOR));
    qr_icon_ = static_cast<HICON>(LoadImageW(
        hinst_, MAKEINTRESOURCEW(IDI_QR_ACTION), IMAGE_ICON,
        dpi_scale(hwnd_, 16), dpi_scale(hwnd_, 16), LR_DEFAULTCOLOR));
    settings_icon_ = static_cast<HICON>(LoadImageW(
        hinst_, MAKEINTRESOURCEW(IDI_SETTINGS_ACTION), IMAGE_ICON,
        dpi_scale(hwnd_, 18), dpi_scale(hwnd_, 18), LR_DEFAULTCOLOR));

    lbl_server_meta_ = CreateWindowW(
        L"STATIC", L"",
        WS_CHILD | WS_VISIBLE,
        dpi_scale(hwnd_, 74), dpi_scale(hwnd_, 44), dpi_scale(hwnd_, 440), dpi_scale(hwnd_, 18),
        hwnd_, nullptr, hinst_, nullptr);
    SendMessageW(lbl_server_meta_, WM_SETFONT, reinterpret_cast<WPARAM>(font_sub_), TRUE);

    // Card 1: Connection Status (status dot drawn at x=36, y=107, d=15dp)
    lbl_peer_status_ = CreateWindowW(
        L"STATIC", L"",
        WS_CHILD | WS_VISIBLE,
        dpi_scale(hwnd_, 58), dpi_scale(hwnd_, 104), dpi_scale(hwnd_, 318), dpi_scale(hwnd_, 22),
        hwnd_, nullptr, hinst_, nullptr);
    SendMessageW(lbl_peer_status_, WM_SETFONT, reinterpret_cast<WPARAM>(font_card_title_), TRUE);

    lbl_peer_detail_ = CreateWindowW(
        L"STATIC", L"",
        WS_CHILD | WS_VISIBLE,
        dpi_scale(hwnd_, 36), dpi_scale(hwnd_, 130), dpi_scale(hwnd_, 340), dpi_scale(hwnd_, 20),
        hwnd_, nullptr, hinst_, nullptr);
    SendMessageW(lbl_peer_detail_, WM_SETFONT, reinterpret_cast<WPARAM>(font_body_), TRUE);

    btn_pair_ = CreateWindowW(
        L"BUTTON", L"Ghép nối (QR)",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        dpi_scale(hwnd_, 382), dpi_scale(hwnd_, 108), dpi_scale(hwnd_, 132), dpi_scale(hwnd_, 34),
        hwnd_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnPair)), hinst_, nullptr);
    SendMessageW(btn_pair_, WM_SETFONT, reinterpret_cast<WPARAM>(font_body_), TRUE);
    SetWindowSubclass(
        btn_pair_,
        pair_btn_subclass_proc,
        kPairBtnSubclassId,
        reinterpret_cast<DWORD_PTR>(&pair_btn_hovered_));

    // Card 2: Optional TextField + Clear X + Primary Action + Hint + Progress
    lbl_input_title_ = CreateWindowW(
        L"STATIC", L"Nội dung cần gửi (tuỳ chọn) — Enter để gửi, Shift+Enter xuống dòng:",
        WS_CHILD | WS_VISIBLE,
        dpi_scale(hwnd_, 36), dpi_scale(hwnd_, 182), dpi_scale(hwnd_, 478), dpi_scale(hwnd_, 20),
        hwnd_, nullptr, hinst_, nullptr);
    SendMessageW(lbl_input_title_, WM_SETFONT, reinterpret_cast<WPARAM>(font_body_), TRUE);

    edit_input_ = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL,
        dpi_scale(hwnd_, 36), dpi_scale(hwnd_, 206), dpi_scale(hwnd_, 440), dpi_scale(hwnd_, 74),
        hwnd_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdEditInput)), hinst_, nullptr);
    SendMessageW(edit_input_, WM_SETFONT, reinterpret_cast<WPARAM>(font_body_), TRUE);
    SetWindowSubclass(edit_input_, input_edit_subclass_proc, kInputSubclassId, 0);

    btn_clear_input_ = CreateWindowW(
        L"BUTTON", L"X",
        WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON,
        dpi_scale(hwnd_, 482), dpi_scale(hwnd_, 206), dpi_scale(hwnd_, 32), dpi_scale(hwnd_, 32),
        hwnd_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnClearInput)), hinst_, nullptr);
    SendMessageW(btn_clear_input_, WM_SETFONT, reinterpret_cast<WPARAM>(font_card_title_), TRUE);

    btn_send_ = CreateWindowW(
        L"BUTTON", L"Gửi clipboard đến điện thoại",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        dpi_scale(hwnd_, 36), dpi_scale(hwnd_, 292), dpi_scale(hwnd_, 380), dpi_scale(hwnd_, 42),
        hwnd_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnSend)), hinst_, nullptr);

    btn_cancel_ = CreateWindowW(
        L"BUTTON", L"Hủy",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON | WS_DISABLED,
        dpi_scale(hwnd_, 426), dpi_scale(hwnd_, 292), dpi_scale(hwnd_, 88), dpi_scale(hwnd_, 42),
        hwnd_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnCancel)), hinst_, nullptr);
    SendMessageW(btn_cancel_, WM_SETFONT, reinterpret_cast<WPARAM>(font_body_), TRUE);

    lbl_input_hint_ = CreateWindowW(
        L"STATIC", L"",
        WS_CHILD | WS_VISIBLE,
        dpi_scale(hwnd_, 36), dpi_scale(hwnd_, 340), dpi_scale(hwnd_, 478), dpi_scale(hwnd_, 20),
        hwnd_, nullptr, hinst_, nullptr);
    update_input_hint_state();

    progress_bar_ = CreateWindowExW(
        0, PROGRESS_CLASSW, nullptr,
        WS_CHILD | WS_VISIBLE | PBS_SMOOTH,
        dpi_scale(hwnd_, 36), dpi_scale(hwnd_, 364), dpi_scale(hwnd_, 478), dpi_scale(hwnd_, 12),
        hwnd_, nullptr, hinst_, nullptr);
    SendMessageW(progress_bar_, PBM_SETRANGE, 0, MAKELPARAM(0, 100));

    // Card 3: Last transfer metadata (no secret clipboard contents)
    lbl_transfer_state_ = CreateWindowW(
        L"STATIC", L"Sẵn sàng truyền clipboard theo thao tác của bạn.",
        WS_CHILD | WS_VISIBLE,
        dpi_scale(hwnd_, 36), dpi_scale(hwnd_, 406), dpi_scale(hwnd_, 478), dpi_scale(hwnd_, 22),
        hwnd_, nullptr, hinst_, nullptr);
    SendMessageW(lbl_transfer_state_, WM_SETFONT, reinterpret_cast<WPARAM>(font_card_title_), TRUE);

    lbl_transfer_meta_ = CreateWindowW(
        L"STATIC", L"Không theo dõi clipboard nền • Không lưu lịch sử clipboard",
        WS_CHILD | WS_VISIBLE,
        dpi_scale(hwnd_, 36), dpi_scale(hwnd_, 432), dpi_scale(hwnd_, 478), dpi_scale(hwnd_, 36),
        hwnd_, nullptr, hinst_, nullptr);
    SendMessageW(lbl_transfer_meta_, WM_SETFONT, reinterpret_cast<WPARAM>(font_body_), TRUE);

    btn_settings_ = CreateWindowW(
        L"BUTTON", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON | BS_ICON,
        dpi_scale(hwnd_, 22), dpi_scale(hwnd_, 486), dpi_scale(hwnd_, 38), dpi_scale(hwnd_, 32),
        hwnd_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnSettings)), hinst_, nullptr);
    if (settings_icon_) {
        SendMessageW(btn_settings_, BM_SETIMAGE, IMAGE_ICON, reinterpret_cast<LPARAM>(settings_icon_));
    }
    tooltip_ = CreateWindowExW(
        WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
        CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
        hwnd_, nullptr, hinst_, nullptr);
    if (tooltip_) {
        TOOLINFOW ti = {};
        ti.cbSize = sizeof(ti);
        ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        ti.hwnd = hwnd_;
        ti.uId = reinterpret_cast<UINT_PTR>(btn_settings_);
        ti.lpszText = const_cast<LPWSTR>(L"Cài đặt & Thiết bị tin cậy");
        SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
    }

    btn_exit_ = CreateWindowW(
        L"BUTTON", L"Ẩn ứng dụng",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        dpi_scale(hwnd_, 200), dpi_scale(hwnd_, 486), dpi_scale(hwnd_, 114), dpi_scale(hwnd_, 32),
        hwnd_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnExit)), hinst_, nullptr);
    SendMessageW(btn_exit_, WM_SETFONT, reinterpret_cast<WPARAM>(font_body_), TRUE);

    btn_exit_full_ = CreateWindowW(
        L"BUTTON", L"Không ẩn, thoát hoàn toàn",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        dpi_scale(hwnd_, 322), dpi_scale(hwnd_, 486), dpi_scale(hwnd_, 208), dpi_scale(hwnd_, 32),
        hwnd_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnExitFull)), hinst_, nullptr);
    SendMessageW(btn_exit_full_, WM_SETFONT, reinterpret_cast<WPARAM>(font_body_), TRUE);
}

void MainWindow::update_input_hint_state() {
    if (!edit_input_ || !lbl_input_hint_) return;
    const int len = GetWindowTextLengthW(edit_input_);
    input_has_text_ = (len > 0);
    if (btn_clear_input_) {
        ShowWindow(btn_clear_input_, input_has_text_ ? SW_SHOW : SW_HIDE);
    }
    if (input_has_text_) {
        SetWindowTextW(
            lbl_input_hint_,
            L"Bấm gửi sẽ tự động copy văn bản ở trên vào Clipboard rồi gửi đến điện thoại");
        SendMessageW(lbl_input_hint_, WM_SETFONT, reinterpret_cast<WPARAM>(font_hint_bold_), TRUE);
    } else {
        SetWindowTextW(
            lbl_input_hint_,
            L"Bạn chưa nhập văn bản vào ô nhập ở trên — bấm gửi sẽ dùng clipboard hiện tại");
        SendMessageW(lbl_input_hint_, WM_SETFONT, reinterpret_cast<WPARAM>(font_sub_), TRUE);
    }
    InvalidateRect(lbl_input_hint_, nullptr, TRUE);
}

void MainWindow::trigger_send_from_input() {
    if (!btn_send_ || !IsWindowEnabled(btn_send_)) {
        return;
    }
    std::string utf8;
    if (edit_input_) {
        const int len = GetWindowTextLengthW(edit_input_);
        if (len > 0) {
            std::wstring wide(static_cast<std::size_t>(len) + 1, L'\0');
            const int copied = GetWindowTextW(edit_input_, wide.data(), len + 1);
            wide.resize(copied > 0 ? static_cast<std::size_t>(copied) : 0);
            utf8 = to_utf8(wide);
        }
    }
    controller_.trigger_send_from_windows(std::move(utf8));
}

void MainWindow::update_connection_ui() {
    const auto id = controller_.identity();
    const auto peer = controller_.coordinator().active_peer();
    const auto trusted = controller_.trust_store().list_devices();

    std::string meta = "Máy tính: " + (id ? id->server_name : "Windows") +
                       "  •  Cổng TLS: " + std::to_string(controller_.bound_port()) +
                       (controller_.mdns_active() ? "  •  mDNS bật" : "");
    SetWindowTextW(lbl_server_meta_, to_wide(meta).c_str());

    peer_connected_ = peer.has_value();
    if (peer.has_value()) {
        SetWindowTextW(lbl_peer_status_, to_wide("Đã kết nối: " + peer->device_name).c_str());
        SetWindowTextW(lbl_peer_detail_, L"Kênh LAN mã hóa TLS đã sẵn sàng để gửi hoặc nhận.");
        SetWindowTextW(btn_send_, L"Gửi clipboard đến điện thoại");
        EnableWindow(btn_send_, TRUE);
        tray_.set_tooltip("Clipboard Quick Send — Đã kết nối: " + peer->device_name);
    } else if (!trusted.empty()) {
        SetWindowTextW(lbl_peer_status_, L"Chưa có điện thoại nào đang mở kết nối");
        SetWindowTextW(
            lbl_peer_detail_,
            to_wide("Đã ghép nối " + std::to_string(trusted.size()) + " thiết bị. Mở app Android để kết nối tự động.").c_str());
        SetWindowTextW(btn_send_, L"Kết nối điện thoại để bắt đầu");
        EnableWindow(btn_send_, FALSE);
        tray_.set_tooltip("Clipboard Quick Send — Chờ điện thoại");
    } else {
        SetWindowTextW(lbl_peer_status_, L"Chưa ghép nối điện thoại");
        SetWindowTextW(lbl_peer_detail_, L"Bấm 'Ghép nối (QR)' để kết nối lần đầu với điện thoại Android.");
        SetWindowTextW(btn_send_, L"Kết nối điện thoại để bắt đầu");
        EnableWindow(btn_send_, FALSE);
        tray_.set_tooltip("Clipboard Quick Send — Chưa ghép nối");
    }
    RECT dot_rc = {
        dpi_scale(hwnd_, 34), dpi_scale(hwnd_, 105),
        dpi_scale(hwnd_, 54), dpi_scale(hwnd_, 125)};
    InvalidateRect(hwnd_, &dot_rc, FALSE);
    InvalidateRect(btn_send_, nullptr, FALSE);
}

void MainWindow::update_transfer_ui(const clipqs::transfer::TransferSnapshot& snap) {
    SetWindowTextW(lbl_transfer_state_, to_wide(friendly_transfer_state_vi(snap)).c_str());

    std::string meta = (snap.direction == clipqs::protocol::Direction::WindowsToAndroid
                            ? "Hướng: Máy tính -> Điện thoại"
                            : "Hướng: Điện thoại -> Máy tính");
    if (!snap.items.empty()) {
        const auto& first = snap.items.front();
        meta += "  •  " + std::to_string(snap.items.size()) + " mục (" +
                first.mime_type + ", " + format_byte_size(snap.total_bytes) + ")";
    }
    SetWindowTextW(lbl_transfer_meta_, to_wide(meta).c_str());

    int pct = 0;
    if (snap.state == clipqs::protocol::TransferState::Completed) {
        pct = 100;
    } else if (snap.total_bytes > 0) {
        pct = static_cast<int>(std::min<std::uint64_t>(
            99ULL, (snap.bytes_transferred * 100ULL) / snap.total_bytes));
    }
    SendMessageW(progress_bar_, PBM_SETPOS, static_cast<WPARAM>(pct), 0);

    const bool active = is_active_transfer(snap.state);
    EnableWindow(btn_cancel_, active ? TRUE : FALSE);
    EnableWindow(btn_send_, (!active && controller_.coordinator().active_peer().has_value()) ? TRUE : FALSE);
    InvalidateRect(btn_send_, nullptr, FALSE);

    if (snap.state == clipqs::protocol::TransferState::Completed &&
        snap.direction == clipqs::protocol::Direction::AndroidToWindows) {
        tray_.show_notification("Clipboard Quick Send", friendly_transfer_state_vi(snap), false);
    } else if (snap.state == clipqs::protocol::TransferState::IntegrityFailed ||
               snap.state == clipqs::protocol::TransferState::Failed) {
        tray_.show_notification("Clipboard Quick Send", friendly_transfer_state_vi(snap), true);
    }
}

void MainWindow::handle_pairing_approval_request() {
    auto prompt = controller_.take_pending_pairing_prompt();
    if (!prompt) {
        return;
    }
    const std::wstring text = to_wide(
        "Thiết bị '" + prompt->client_name + "' (ID: " +
        prompt->client_device_id.substr(0, 8) + "...) muốn ghép nối với máy tính này.\n\n"
        "Cho phép thiết bị này kết nối?");
    const int res = MessageBoxW(
        hwnd_,
        text.c_str(),
        L"Xác nhận ghép nối — Clipboard Quick Send",
        MB_YESNO | MB_ICONQUESTION | MB_TOPMOST);
    try {
        prompt->decision.set_value(res == IDYES);
    } catch (...) {
    }
}

void MainWindow::paint_background(HDC hdc) {
    RECT client = {};
    GetClientRect(hwnd_, &client);
    FillRect(hdc, &client, brush_bg_);

    // Top dark Slate banner
    const int header_h = dpi_scale(hwnd_, 76);
    RECT hdr_rc = {0, 0, client.right, header_h};
    HBRUSH slate_br = CreateSolidBrush(kColorSlateDark);
    FillRect(hdc, &hdr_rc, slate_br);
    DeleteObject(slate_br);

    // Accent Teal underline bar
    RECT accent = {0, header_h, client.right, header_h + dpi_scale(hwnd_, 3)};
    HBRUSH teal_br = CreateSolidBrush(kColorTeal);
    FillRect(hdc, &accent, teal_br);
    DeleteObject(teal_br);

    if (header_icon_) {
        DrawIconEx(
            hdc,
            dpi_scale(hwnd_, 24),
            dpi_scale(hwnd_, 20),
            header_icon_,
            dpi_scale(hwnd_, 36),
            dpi_scale(hwnd_, 36),
            0, nullptr, DI_NORMAL);
    }

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(255, 255, 255));
    HFONT old_f = static_cast<HFONT>(SelectObject(hdc, font_header_));
    RECT title_rc = {dpi_scale(hwnd_, 74), dpi_scale(hwnd_, 16), dpi_scale(hwnd_, 492), dpi_scale(hwnd_, 42)};
    DrawTextW(hdc, L"Clipboard Quick Send", -1, &title_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SelectObject(hdc, old_f);

    if (update_available_) {
        draw_status_dot(
            hdc,
            dpi_scale(hwnd_, 514),
            dpi_scale(hwnd_, 24),
            dpi_scale(hwnd_, 14),
            kColorUpdateAmber,
            kColorSlateDark);
    }

    // White rounded cards with subtle border
    HBRUSH border_br = CreateSolidBrush(RGB(0xD9, 0xE2, 0xEC));
    auto draw_card = [&](int top_dp, int bottom_dp) {
        RECT card = {
            dpi_scale(hwnd_, 22), dpi_scale(hwnd_, top_dp),
            dpi_scale(hwnd_, 530), dpi_scale(hwnd_, bottom_dp)};
        FillRect(hdc, &card, brush_card_);
        FrameRect(hdc, &card, border_br);
    };
    draw_card(92, 162);
    draw_card(172, 386);
    draw_card(396, 476);
    DeleteObject(border_br);

    // Anti-aliased round connection status indicator dot left of Card 1 heading
    const COLORREF dot_color = peer_connected_ ? kColorTeal : RGB(0x9A, 0xA5, 0xB1);
    draw_status_dot(hdc, dpi_scale(hwnd_, 36), dpi_scale(hwnd_, 107), dpi_scale(hwnd_, 15), dot_color, kColorCardBg);
}

void MainWindow::draw_status_dot(HDC hdc, int x, int y, int diameter, COLORREF color, COLORREF bg) {
    if (diameter <= 0) return;
    std::vector<DWORD> pixels(static_cast<std::size_t>(diameter) * static_cast<std::size_t>(diameter));
    const double cx = (diameter - 1) * 0.5;
    const double cy = (diameter - 1) * 0.5;
    const double r = diameter * 0.5 - 0.6;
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

void MainWindow::paint_pair_button(const DRAWITEMSTRUCT* dis) {
    if (!dis) return;
    const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
    const bool pressed = (dis->itemState & ODS_SELECTED) != 0;
    const bool focused = (dis->itemState & ODS_FOCUS) != 0;

    // Match native non-manifested BS_PUSHBUTTON visual style used by "Ẩn ứng dụng" / "Không ẩn, thoát hoàn toàn".
    RECT rc = dis->rcItem;
    UINT flags = DFCS_BUTTONPUSH | (pressed ? DFCS_PUSHED : 0) | (disabled ? DFCS_INACTIVE : 0);
    DrawFrameControl(dis->hDC, &rc, DFC_BUTTON, flags);
    if (pressed) {
        OffsetRect(&rc, 1, 1);
    }

    SetBkMode(dis->hDC, TRANSPARENT);
    SetTextColor(dis->hDC, disabled ? GetSysColor(COLOR_GRAYTEXT) : GetSysColor(COLOR_BTNTEXT));
    HFONT old_f = static_cast<HFONT>(SelectObject(dis->hDC, font_body_));
    const wchar_t* label = L"Ghép nối (QR)";
    RECT calc_rc = {0, 0, 0, 0};
    DrawTextW(dis->hDC, label, -1, &calc_rc, DT_CALCRECT | DT_SINGLELINE);
    const int text_w = calc_rc.right - calc_rc.left;
    const int icon_sz = qr_icon_ ? dpi_scale(hwnd_, 16) : 0;
    const int gap = qr_icon_ ? dpi_scale(hwnd_, 6) : 0;
    const int total_w = icon_sz + gap + text_w;
    const int btn_w = dis->rcItem.right - dis->rcItem.left;
    const int btn_h = dis->rcItem.bottom - dis->rcItem.top;
    const int start_x = dis->rcItem.left + (std::max)(0, (btn_w - total_w) / 2);

    if (qr_icon_) {
        const int icon_y = rc.top + (std::max)(0, (btn_h - icon_sz) / 2);
        DrawIconEx(dis->hDC, start_x, icon_y, qr_icon_, icon_sz, icon_sz, 0, nullptr, DI_NORMAL);
    }
    RECT txt_rc = {start_x + icon_sz + gap, rc.top, start_x + total_w + 2, rc.bottom};
    DrawTextW(dis->hDC, label, -1, &txt_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dis->hDC, old_f);

    if (focused) {
        RECT focus_rc = dis->rcItem;
        InflateRect(&focus_rc, -3, -3);
        DrawFocusRect(dis->hDC, &focus_rc);
    }
}

void MainWindow::paint_owner_button(const DRAWITEMSTRUCT* dis) {
    if (!dis) return;
    const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
    const bool pressed = (dis->itemState & ODS_SELECTED) != 0;
    COLORREF fill = disabled
                        ? RGB(0x9A, 0xA5, 0xB1)
                        : (pressed ? RGB(0x09, 0x73, 0x69) : kColorTeal);
    HBRUSH bg_br = CreateSolidBrush(fill);
    FillRect(dis->hDC, &dis->rcItem, bg_br);
    DeleteObject(bg_br);

    SetBkMode(dis->hDC, TRANSPARENT);
    SetTextColor(dis->hDC, RGB(255, 255, 255));
    HFONT old_f = static_cast<HFONT>(SelectObject(dis->hDC, font_btn_primary_));
    const wchar_t* label = peer_connected_
                               ? L"Gửi clipboard đến điện thoại"
                               : L"Kết nối điện thoại để bắt đầu";
    RECT calc_rc = {0, 0, 0, 0};
    DrawTextW(dis->hDC, label, -1, &calc_rc, DT_CALCRECT | DT_SINGLELINE);
    const int text_w = calc_rc.right - calc_rc.left;
    const bool show_icon = (peer_connected_ && send_icon_ != nullptr);
    const int icon_sz = show_icon ? dpi_scale(hwnd_, 18) : 0;
    const int gap = show_icon ? dpi_scale(hwnd_, 8) : 0;
    const int total_w = text_w + gap + icon_sz;
    const int btn_w = dis->rcItem.right - dis->rcItem.left;
    const int btn_h = dis->rcItem.bottom - dis->rcItem.top;
    const int start_x = dis->rcItem.left + (std::max)(0, (btn_w - total_w) / 2);

    RECT txt_rc = {start_x, dis->rcItem.top, start_x + text_w + 2, dis->rcItem.bottom};
    DrawTextW(dis->hDC, label, -1, &txt_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dis->hDC, old_f);

    if (show_icon) {
        const int icon_x = start_x + text_w + gap;
        const int icon_y = dis->rcItem.top + (std::max)(0, (btn_h - icon_sz) / 2);
        DrawIconEx(dis->hDC, icon_x, icon_y, send_icon_, icon_sz, icon_sz, 0, nullptr, DI_NORMAL);
    }

    if (dis->itemState & ODS_FOCUS) {
        RECT focus_rc = dis->rcItem;
        InflateRect(&focus_rc, -3, -3);
        DrawFocusRect(dis->hDC, &focus_rc);
    }
}

void MainWindow::open_pairing() {
    show_and_focus();
    show_pairing_dialog(hwnd_, hinst_, controller_);
    update_connection_ui();
}

void MainWindow::apply_global_hotkey(bool enabled, UINT modifiers, UINT vk) {
    if (hwnd_ && hotkey_registered_) {
        UnregisterHotKey(hwnd_, kHotkeyShowApp);
        hotkey_registered_ = false;
    }
    hotkey_conflict_ = false;
    if (!enabled || !hwnd_) {
        return;
    }
    if (!is_valid_custom_hotkey(modifiers, vk)) {
        modifiers = MOD_CONTROL | MOD_ALT;
        vk = '8';
    }
    if (RegisterHotKey(hwnd_, kHotkeyShowApp, modifiers | MOD_NOREPEAT, vk)) {
        hotkey_registered_ = true;
    } else {
        hotkey_conflict_ = true;
    }
}

void MainWindow::open_settings() {
    show_and_focus();
    // Temporarily release active hotkey so pressing it while recording a new one won't interrupt.
    if (hwnd_ && hotkey_registered_) {
        UnregisterHotKey(hwnd_, kHotkeyShowApp);
        hotkey_registered_ = false;
    }
    settings_open_ = true;
    const bool saved = show_settings_dialog(hwnd_, hinst_, controller_, hotkey_conflict_);
    settings_open_ = false;
    if (launch_verified_installer_if_ready()) {
        return;
    }
    const auto cfg = controller_.get_settings();
    apply_global_hotkey(cfg.enable_global_hotkey, cfg.hotkey_modifiers, cfg.hotkey_vk);
    if (saved && cfg.enable_global_hotkey && hotkey_conflict_) {
        const std::wstring msg =
            L"Không thể đăng ký phím tắt " +
            format_hotkey_label(cfg.hotkey_modifiers, cfg.hotkey_vk) +
            L" vì đang được Windows hoặc ứng dụng khác sử dụng.\n\nBạn có thể đổi sang tổ hợp khác trong Cài đặt.";
        MessageBoxW(
            hwnd_,
            msg.c_str(),
            L"Xung đột phím tắt — Clipboard Quick Send",
            MB_OK | MB_ICONWARNING);
    }
    update_connection_ui();
}

bool MainWindow::launch_verified_installer_if_ready() {
    std::filesystem::path installer_path;
    if (!controller_.mark_verified_installer_launched(installer_path)) {
        return false;
    }
    const HINSTANCE exec_rc = ShellExecuteW(
        hwnd_, L"open", installer_path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(exec_rc) > 32) {
        allow_real_close_ = true;
        DestroyWindow(hwnd_);
        return true;
    }
    MessageBoxW(
        hwnd_,
        L"Không thể khởi chạy bộ cài đặt bản cập nhật. Hãy thử lại trong Cài đặt.",
        L"Cập nhật — Clipboard Quick Send",
        MB_OK | MB_ICONERROR);
    return false;
}

void MainWindow::handle_update_state_changed() {
    const auto st = controller_.update_state_snapshot();
    const bool has_update = st.available_info.has_value();
    const std::string new_ver = has_update ? st.available_info->version : std::string{};
    if (has_update != update_available_ || new_ver != available_update_version_) {
        update_available_ = has_update;
        available_update_version_ = new_ver;
        RECT hdr_dot = {
            dpi_scale(hwnd_, 496), dpi_scale(hwnd_, 8),
            dpi_scale(hwnd_, 544), dpi_scale(hwnd_, 56)};
        InvalidateRect(hwnd_, &hdr_dot, FALSE);
    }

    if (!settings_open_) {
        launch_verified_installer_if_ready();
    }
}

LRESULT MainWindow::wnd_proc(UINT msg, WPARAM wp, LPARAM lp) {
    if (show_broadcast_msg_ != 0 && msg == show_broadcast_msg_) {
        show_and_focus();
        return 0;
    }

    switch (msg) {
        case WM_CREATE:
            create_controls();
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd_, &ps);
            paint_background(hdc);
            EndPaint(hwnd_, &ps);
            return 0;
        }
        case WM_DRAWITEM:
            if (wp == kIdBtnSend) {
                paint_owner_button(reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
                return TRUE;
            }
            if (wp == kIdBtnPair) {
                paint_pair_button(reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
                return TRUE;
            }
            break;
        case WM_CTLCOLORSTATIC: {
            HDC hdc = reinterpret_cast<HDC>(wp);
            HWND ctrl = reinterpret_cast<HWND>(lp);
            SetBkMode(hdc, TRANSPARENT);
            if (ctrl == lbl_server_meta_) {
                SetTextColor(hdc, RGB(0xCB, 0xD5, 0xE1));
                static HBRUSH hdr_br = CreateSolidBrush(kColorSlateDark);
                return reinterpret_cast<LRESULT>(hdr_br);
            }
            if (ctrl == lbl_input_hint_) {
                SetTextColor(hdc, input_has_text_ ? kColorTeal : kColorTextMuted);
                return reinterpret_cast<LRESULT>(brush_card_);
            }
            if (ctrl == lbl_peer_detail_ || ctrl == lbl_transfer_meta_) {
                SetTextColor(hdc, kColorTextMuted);
            } else {
                SetTextColor(hdc, kColorSlateDark);
            }
            return reinterpret_cast<LRESULT>(brush_card_);
        }
        case WM_COMMAND: {
            const UINT cmd = LOWORD(wp);
            const UINT notif = HIWORD(wp);
            if (cmd == kIdEditInput && notif == EN_CHANGE) {
                update_input_hint_state();
                return 0;
            }
            switch (cmd) {
                case IDOK:
                case kIdBtnSend:
                    trigger_send_from_input();
                    return 0;
                case kTrayCmdSendToPhone:
                    controller_.trigger_send_from_windows();
                    return 0;
                case kIdBtnClearInput:
                    if (edit_input_) {
                        SendMessageW(edit_input_, EM_SETSEL, 0, -1);
                        SendMessageW(edit_input_, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L""));
                        update_input_hint_state();
                        SetFocus(edit_input_);
                    }
                    return 0;
                case kIdBtnCancel:
                    controller_.cancel_active_transfer();
                    return 0;
                case kIdBtnPair:
                case kTrayCmdOpenPairing:
                    open_pairing();
                    return 0;
                case kIdBtnSettings:
                case kTrayCmdOpenSettings:
                case kTrayCmdOpenUpdates:
                    open_settings();
                    return 0;
                case kIdBtnExit:
                case IDCANCEL:
                    PostMessageW(hwnd_, WM_CLOSE, 0, 0);
                    return 0;
                case kIdBtnExitFull:
                case kTrayCmdExit:
                    allow_real_close_ = true;
                    DestroyWindow(hwnd_);
                    return 0;
                case kTrayCmdShowMain:
                    show_and_focus();
                    return 0;
                default:
                    break;
            }
            break;
        }
        case WM_APP_TRAY_CALLBACK: {
            const UINT ev = LOWORD(lp);
            if (ev == WM_LBUTTONDBLCLK || ev == WM_LBUTTONUP) {
                show_and_focus();
            } else if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
                tray_.show_context_menu(
                    controller_.coordinator().active_peer().has_value(),
                    available_update_version_);
            }
            return 0;
        }
        case WM_APP_PEER_CHANGED: {
            std::optional<clipqs::transfer::PeerSessionInfo> peer;
            controller_.take_pending_peer(peer);
            update_connection_ui();
            return 0;
        }
        case WM_APP_TRANSFER_UPDATED: {
            if (const auto snap = controller_.take_pending_transfer()) {
                update_transfer_ui(*snap);
            }
            return 0;
        }
        case WM_APP_SELECTION_REQUIRED: {
            if (!chooser_open_) {
                if (const auto snap = controller_.take_pending_selection()) {
                    chooser_open_ = true;
                    show_and_focus();
                    show_chooser_dialog(hwnd_, hinst_, controller_, *snap);
                    chooser_open_ = false;
                }
            }
            return 0;
        }
        case WM_APP_PAIR_APPROVAL_REQ:
            handle_pairing_approval_request();
            return 0;
        case WM_APP_PAIR_COMPLETED:
            update_connection_ui();
            if (wp == 1) {
                tray_.show_notification("Clipboard Quick Send", "Ghép nối thiết bị mới thành công!", false);
            }
            return 0;
        case WM_APP_UPDATE_STATE_CHANGED:
            handle_update_state_changed();
            return 0;
        case WM_LBUTTONDOWN:
            if (edit_input_ && GetFocus() == edit_input_) {
                SetFocus(hwnd_);
            }
            return 0;
        case WM_LBUTTONUP: {
            if (update_available_) {
                const int mx = static_cast<short>(LOWORD(lp));
                const int my = static_cast<short>(HIWORD(lp));
                RECT hit = {
                    dpi_scale(hwnd_, 498), dpi_scale(hwnd_, 10),
                    dpi_scale(hwnd_, 542), dpi_scale(hwnd_, 54)};
                POINT pt = {mx, my};
                if (PtInRect(&hit, pt)) {
                    open_settings();
                    return 0;
                }
            }
            break;
        }
        case WM_SETCURSOR: {
            if (update_available_ && LOWORD(lp) == HTCLIENT) {
                POINT pt = {};
                GetCursorPos(&pt);
                ScreenToClient(hwnd_, &pt);
                RECT hit = {
                    dpi_scale(hwnd_, 498), dpi_scale(hwnd_, 10),
                    dpi_scale(hwnd_, 542), dpi_scale(hwnd_, 54)};
                if (PtInRect(&hit, pt)) {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                    return TRUE;
                }
            }
            break;
        }
        case WM_SETTINGCHANGE:
            tray_.refresh_theme_icon();
            return 0;
        case WM_CLOSE: {
            const auto settings = controller_.get_settings();
            if (!allow_real_close_ && settings.minimize_to_tray) {
                ShowWindow(hwnd_, SW_HIDE);
                tray_.show_notification(
                    "Clipboard Quick Send",
                    "Ứng dụng đang chạy gọn ở khay hệ thống.",
                    false);
                return 0;
            }
            DestroyWindow(hwnd_);
            return 0;
        }
        case WM_HOTKEY:
            if (static_cast<int>(wp) == kHotkeyShowApp) {
                show_and_focus();
                return 0;
            }
            break;
        case WM_DESTROY:
            if (hotkey_registered_) {
                UnregisterHotKey(hwnd_, kHotkeyShowApp);
                hotkey_registered_ = false;
            }
            controller_.shutdown();
            tray_.remove();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

}  // namespace clipqs::ui
