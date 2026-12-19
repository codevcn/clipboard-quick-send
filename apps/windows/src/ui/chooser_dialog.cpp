#include "ui/chooser_dialog.hpp"

#include "clipboard/webp_codec.hpp"
#include "image_wic.hpp"
#include "resource.h"
#include "ui/win_ui_helpers.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace clipqs::ui {
namespace {

constexpr int kIdListItems = 2001;
constexpr int kIdBtnApply = 2002;
constexpr int kIdBtnReject = 2003;
constexpr UINT WM_APP_PREVIEW_READY = WM_APP + 50;
constexpr UINT WM_APP_APPLY_DONE = WM_APP + 51;
constexpr std::size_t kMaxPreviewWorkers = 2;

struct ChooserDialogState {
    struct PreviewWorker {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };

    AppController* controller = nullptr;
    clipqs::transfer::TransferSnapshot snapshot;
    HWND hwnd = nullptr;
    HWND list_items = nullptr;
    HWND edit_text_preview = nullptr;
    HWND btn_apply = nullptr;
    HWND btn_reject = nullptr;
    HFONT title_font = nullptr;
    HFONT body_font = nullptr;
    clip_poc::DecodedImage preview_image;
    bool has_preview_image = false;
    std::mutex preview_mutex;
    std::uint64_t active_preview_seq = 0;
    std::uint64_t pending_seq = 0;
    bool pending_is_text = false;
    std::string pending_text;
    clip_poc::DecodedImage pending_image;
    bool pending_has_image = false;
    int deferred_preview_idx = -1;
    bool applying = false;
    std::atomic<bool> closing{false};
    std::vector<PreviewWorker> workers;
    PreviewWorker apply_worker;
    bool open = true;
};

void reap_finished_preview_workers(const std::shared_ptr<ChooserDialogState>& st) {
    for (auto it = st->workers.begin(); it != st->workers.end();) {
        if (it->done && it->done->load(std::memory_order_acquire)) {
            if (it->thread.joinable()) {
                it->thread.join();
            }
            it = st->workers.erase(it);
        } else {
            ++it;
        }
    }
}

void load_selected_preview(const std::shared_ptr<ChooserDialogState>& st) {
    if (!st || st->closing.load(std::memory_order_acquire) || st->applying) {
        return;
    }
    reap_finished_preview_workers(st);
    const int idx = static_cast<int>(SendMessageW(st->list_items, LB_GETCURSEL, 0, 0));
    if (idx < 0 || static_cast<std::size_t>(idx) >= st->snapshot.items.size()) {
        return;
    }
    if (st->workers.size() >= kMaxPreviewWorkers) {
        // Bound concurrent preview image decodes to <= 2 workers; coalesce rapid changes to latest item.
        st->deferred_preview_idx = idx;
        return;
    }
    st->deferred_preview_idx = -1;

    std::uint64_t seq = 0;
    {
        std::lock_guard<std::mutex> lock(st->preview_mutex);
        seq = ++st->active_preview_seq;
        st->has_preview_image = false;
        st->preview_image.bgra_pixels.clear();
    }
    const auto item = st->snapshot.items[static_cast<std::size_t>(idx)];
    SetWindowTextW(st->edit_text_preview, L"Đang tải bản xem trước...");
    ShowWindow(st->edit_text_preview, SW_SHOW);
    const RECT rc = {dpi_scale(st->hwnd, 260), dpi_scale(st->hwnd, 52),
                     dpi_scale(st->hwnd, 560), dpi_scale(st->hwnd, 282)};
    InvalidateRect(st->hwnd, &rc, TRUE);

    auto done = std::make_shared<std::atomic<bool>>(false);
    const std::string transfer_id = st->snapshot.transfer_id;
    HWND hwnd = st->hwnd;
    st->workers.push_back(ChooserDialogState::PreviewWorker{
        std::thread([st, hwnd, seq, transfer_id, item, done]() {
            if (st->closing.load(std::memory_order_acquire)) {
                done->store(true, std::memory_order_release);
                return;
            }
            std::string text_utf8;
            std::vector<std::uint8_t> img_bytes;
            std::string mime;
            const bool loaded = st->controller->coordinator().get_staged_item_preview_for_ui(
                transfer_id, item.item_id, text_utf8, img_bytes, mime);

            bool is_text = (item.kind == clipqs::protocol::ItemKind::Text);
            std::string display_text;
            clip_poc::DecodedImage decoded;
            bool has_img = false;

            if (!loaded) {
                is_text = true;
                display_text = "(Không thể xem trước mục này)";
            } else if (is_text) {
                display_text = std::move(text_utf8);
            } else if (!st->closing.load(std::memory_order_acquire)) {
                clip_poc::ImageLimits lim;
                std::string err;
                if (mime == "image/webp" || clipqs::clipboard::looks_like_webp(img_bytes)) {
                    has_img = clipqs::clipboard::decode_webp_to_bgra(img_bytes, lim, decoded, err);
                } else {
                    std::string det_mime;
                    has_img = clip_poc::decode_encoded_image_to_bgra(img_bytes, lim, decoded, det_mime, err);
                }
                if (!has_img) {
                    is_text = true;
                    display_text = "(Không thể giải mã ảnh xem trước)";
                }
            }

            bool post = false;
            {
                std::lock_guard<std::mutex> lock(st->preview_mutex);
                if (!st->closing.load(std::memory_order_acquire) && seq == st->active_preview_seq) {
                    st->pending_seq = seq;
                    st->pending_is_text = is_text;
                    st->pending_text = std::move(display_text);
                    st->pending_image = std::move(decoded);
                    st->pending_has_image = has_img;
                    post = true;
                }
            }
            if (!st->closing.load(std::memory_order_acquire)) {
                PostMessageW(hwnd, WM_APP_PREVIEW_READY, static_cast<WPARAM>(post ? seq : 0), 0);
            }
            done->store(true, std::memory_order_release);
        }),
        done});
}

void paint_image_preview(const ChooserDialogState* st, HDC hdc) {
    if (!st->has_preview_image || st->preview_image.width == 0 || st->preview_image.height == 0) {
        return;
    }
    const int left = dpi_scale(st->hwnd, 260);
    const int top = dpi_scale(st->hwnd, 52);
    const int box_w = dpi_scale(st->hwnd, 295);
    const int box_h = dpi_scale(st->hwnd, 225);

    HBRUSH white_br = CreateSolidBrush(RGB(255, 255, 255));
    RECT frame = {left, top, left + box_w, top + box_h};
    FillRect(hdc, &frame, white_br);
    DeleteObject(white_br);

    const double sx = static_cast<double>(box_w) / static_cast<double>(st->preview_image.width);
    const double sy = static_cast<double>(box_h) / static_cast<double>(st->preview_image.height);
    const double scale = (std::min)(sx, sy);
    const int dst_w = (std::max)(1, static_cast<int>(st->preview_image.width * scale));
    const int dst_h = (std::max)(1, static_cast<int>(st->preview_image.height * scale));
    const int dst_x = left + (box_w - dst_w) / 2;
    const int dst_y = top + (box_h - dst_h) / 2;

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(st->preview_image.width);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(st->preview_image.height);  // Top-down BGRA
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    SetStretchBltMode(hdc, HALFTONE);
    StretchDIBits(
        hdc,
        dst_x, dst_y, dst_w, dst_h,
        0, 0,
        static_cast<int>(st->preview_image.width),
        static_cast<int>(st->preview_image.height),
        st->preview_image.bgra_pixels.data(),
        &bmi,
        DIB_RGB_COLORS,
        SRCCOPY);
}

LRESULT CALLBACK chooser_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* holder = reinterpret_cast<std::shared_ptr<ChooserDialogState>*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    std::shared_ptr<ChooserDialogState> st = holder ? *holder : nullptr;
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            holder = static_cast<std::shared_ptr<ChooserDialogState>*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(holder));
            st = holder ? *holder : nullptr;
            if (!st) return -1;
            st->hwnd = hwnd;
            st->title_font = create_ui_font(hwnd, 10, FW_SEMIBOLD);
            st->body_font = create_ui_font(hwnd, 9, FW_NORMAL);

            const std::wstring header_text =
                st->snapshot.items.size() > 1
                    ? L"Điện thoại đã gửi nhiều mục — hãy chọn 1 mục để đưa vào Clipboard Windows:"
                    : to_wide("Xác nhận nhận clipboard từ " + st->snapshot.device_name + ":");
            HWND hdr = CreateWindowW(
                L"STATIC", header_text.c_str(),
                WS_CHILD | WS_VISIBLE,
                dpi_scale(hwnd, 16), dpi_scale(hwnd, 16), dpi_scale(hwnd, 540), dpi_scale(hwnd, 24),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(hdr, WM_SETFONT, reinterpret_cast<WPARAM>(st->title_font), TRUE);

            st->list_items = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                dpi_scale(hwnd, 16), dpi_scale(hwnd, 52), dpi_scale(hwnd, 230), dpi_scale(hwnd, 225),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdListItems)), nullptr, nullptr);
            SendMessageW(st->list_items, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            for (std::size_t i = 0; i < st->snapshot.items.size(); ++i) {
                const auto& item = st->snapshot.items[i];
                const std::string label = std::to_string(i + 1) + ". " +
                                          (item.kind == clipqs::protocol::ItemKind::Text ? "Văn bản" : "Ảnh") +
                                          " (" + format_byte_size(item.size_bytes) + ")";
                SendMessageW(st->list_items, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(to_wide(label).c_str()));
            }
            SendMessageW(st->list_items, LB_SETCURSEL, 0, 0);

            st->edit_text_preview = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", L"",
                WS_CHILD | ES_MULTILINE | ES_READONLY | WS_VSCROLL,
                dpi_scale(hwnd, 260), dpi_scale(hwnd, 52), dpi_scale(hwnd, 295), dpi_scale(hwnd, 225),
                hwnd, nullptr, nullptr, nullptr);
            SendMessageW(st->edit_text_preview, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            st->btn_apply = CreateWindowW(
                L"BUTTON", L"Đưa vào Clipboard Windows",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                dpi_scale(hwnd, 235), dpi_scale(hwnd, 294), dpi_scale(hwnd, 200), dpi_scale(hwnd, 34),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnApply)), nullptr, nullptr);
            SendMessageW(st->btn_apply, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            st->btn_reject = CreateWindowW(
                L"BUTTON", L"Hủy",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                dpi_scale(hwnd, 450), dpi_scale(hwnd, 294), dpi_scale(hwnd, 105), dpi_scale(hwnd, 34),
                hwnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdBtnReject)), nullptr, nullptr);
            SendMessageW(st->btn_reject, WM_SETFONT, reinterpret_cast<WPARAM>(st->body_font), TRUE);

            load_selected_preview(st);
            return 0;
        }
        case WM_APP_PREVIEW_READY: {
            if (!st || st->closing.load(std::memory_order_acquire)) {
                return 0;
            }
            bool is_text = true;
            std::string text_copy;
            clip_poc::DecodedImage img_copy;
            bool has_img = false;
            bool match = false;
            if (wp != 0) {
                std::lock_guard<std::mutex> lock(st->preview_mutex);
                if (st->pending_seq == static_cast<std::uint64_t>(wp) &&
                    st->pending_seq == st->active_preview_seq) {
                    match = true;
                    is_text = st->pending_is_text;
                    text_copy = st->pending_text;
                    img_copy = std::move(st->pending_image);
                    has_img = st->pending_has_image;
                }
            }
            if (match && !st->applying) {
                if (is_text) {
                    st->has_preview_image = false;
                    SetWindowTextW(st->edit_text_preview, to_wide(text_copy).c_str());
                    ShowWindow(st->edit_text_preview, SW_SHOW);
                } else {
                    ShowWindow(st->edit_text_preview, SW_HIDE);
                    st->preview_image = std::move(img_copy);
                    st->has_preview_image = has_img;
                }
                const RECT rc = {dpi_scale(hwnd, 260), dpi_scale(hwnd, 52),
                                 dpi_scale(hwnd, 560), dpi_scale(hwnd, 282)};
                InvalidateRect(hwnd, &rc, TRUE);
            }
            reap_finished_preview_workers(st);
            if (st->deferred_preview_idx >= 0 && !st->applying) {
                load_selected_preview(st);
            }
            return 0;
        }
        case WM_APP_APPLY_DONE: {
            if (st && !st->closing.load(std::memory_order_acquire)) {
                DestroyWindow(hwnd);
            }
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            if (st) {
                paint_image_preview(st.get(), hdc);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_COMMAND:
            if (!st || st->applying) break;
            if (LOWORD(wp) == kIdListItems && HIWORD(wp) == LBN_SELCHANGE) {
                load_selected_preview(st);
            } else if (LOWORD(wp) == kIdBtnApply) {
                const int idx = static_cast<int>(SendMessageW(st->list_items, LB_GETCURSEL, 0, 0));
                if (idx >= 0 && static_cast<std::size_t>(idx) < st->snapshot.items.size()) {
                    st->applying = true;
                    EnableWindow(st->btn_apply, FALSE);
                    EnableWindow(st->btn_reject, FALSE);
                    EnableWindow(st->list_items, FALSE);
                    SetWindowTextW(st->btn_apply, L"Đang dán vào Clipboard...");
                    const std::string transfer_id = st->snapshot.transfer_id;
                    const std::string item_id = st->snapshot.items[static_cast<std::size_t>(idx)].item_id;
                    auto apply_done = std::make_shared<std::atomic<bool>>(false);
                    st->apply_worker = ChooserDialogState::PreviewWorker{
                        std::thread([st, hwnd, transfer_id, item_id, apply_done]() {
                            const bool ok = st->controller->coordinator().select_and_apply_item(
                                transfer_id, item_id);
                            if (!st->closing.load(std::memory_order_acquire)) {
                                PostMessageW(hwnd, WM_APP_APPLY_DONE, ok ? 1 : 0, 0);
                            }
                            apply_done->store(true, std::memory_order_release);
                        }),
                        apply_done};
                } else {
                    DestroyWindow(hwnd);
                }
            } else if (LOWORD(wp) == kIdBtnReject) {
                st->controller->coordinator().reject_awaiting_transfer(st->snapshot.transfer_id);
                DestroyWindow(hwnd);
            }
            return 0;
        case WM_CLOSE:
            if (st && st->controller && !st->applying) {
                st->controller->coordinator().reject_awaiting_transfer(st->snapshot.transfer_id);
            }
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (st) {
                st->closing.store(true, std::memory_order_release);
                if (st->controller) {
                    for (auto& w : st->workers) {
                        if (w.done && w.done->load(std::memory_order_acquire)) {
                            if (w.thread.joinable()) w.thread.join();
                        } else if (w.thread.joinable()) {
                            st->controller->adopt_ui_worker(std::move(w.thread), w.done);
                        }
                    }
                    st->workers.clear();
                    if (st->apply_worker.thread.joinable()) {
                        if (st->apply_worker.done && st->apply_worker.done->load(std::memory_order_acquire)) {
                            st->apply_worker.thread.join();
                        } else {
                            st->controller->adopt_ui_worker(
                                std::move(st->apply_worker.thread), st->apply_worker.done);
                        }
                    }
                }
                if (st->title_font) DeleteObject(st->title_font);
                if (st->body_font) DeleteObject(st->body_font);
                st->open = false;
            }
            delete holder;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void register_class_once(HINSTANCE hinst) {
    static bool registered = false;
    if (registered) return;
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = chooser_wnd_proc;
    wc.hInstance = hinst;
    wc.hIcon = LoadIconW(hinst, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = L"ClipQS_ChooserDialog";
    RegisterClassExW(&wc);
    registered = true;
}

}  // namespace

void show_chooser_dialog(
    HWND parent,
    HINSTANCE hinst,
    AppController& controller,
    const clipqs::transfer::TransferSnapshot& snapshot) {
    register_class_once(hinst);
    auto st = std::make_shared<ChooserDialogState>();
    st->controller = &controller;
    st->snapshot = snapshot;

    const int w = dpi_scale(parent, 585);
    const int h = dpi_scale(parent, 385);
    RECT pr = {};
    GetWindowRect(parent, &pr);
    const int x = pr.left + (std::max)(0L, ((pr.right - pr.left) - w) / 2);
    const int y = pr.top + (std::max)(0L, ((pr.bottom - pr.top) - h) / 2);

    auto* holder = new std::shared_ptr<ChooserDialogState>(st);
    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        L"ClipQS_ChooserDialog",
        L"Chọn mục nhận vào Clipboard — Clipboard Quick Send",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, w, h,
        parent, nullptr, hinst, holder);
    if (!dlg) {
        delete holder;
        return;
    }

    EnableWindow(parent, FALSE);
    MSG msg;
    while (st->open && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    EnableWindow(parent, TRUE);
    SetForegroundWindow(parent);
}

}  // namespace clipqs::ui
