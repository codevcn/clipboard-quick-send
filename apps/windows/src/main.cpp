#include "clipboard_win.hpp"
#include "image_wic.hpp"
#include "sha256_cng.hpp"

#include <windows.h>
#include <shellapi.h>

#include <cstdint>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

std::string wide_to_utf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    const int n = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
        nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
        out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int n = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
        nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
        out.data(), n);
    return out;
}

bool read_file_bytes(const std::wstring& path, std::vector<std::uint8_t>& out, std::string& err) {
    HANDLE h = CreateFileW(
        path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = "Failed to open input file";
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size) || size.QuadPart < 0 || size.QuadPart > 100LL * 1024LL * 1024LL) {
        CloseHandle(h);
        err = "File size invalid or exceeds 100 MiB";
        return false;
    }
    out.resize(static_cast<std::size_t>(size.QuadPart));
    DWORD total_read = 0;
    while (total_read < out.size()) {
        DWORD chunk = 0;
        if (!ReadFile(h, out.data() + total_read,
                      static_cast<DWORD>(out.size() - total_read), &chunk, nullptr) ||
            chunk == 0) {
            CloseHandle(h);
            err = "ReadFile failed";
            return false;
        }
        total_read += chunk;
    }
    CloseHandle(h);
    return true;
}

bool write_file_bytes(const std::wstring& path, std::span<const std::uint8_t> data, std::string& err) {
    HANDLE h = CreateFileW(
        path.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = "Failed to create output file";
        return false;
    }
    DWORD total_written = 0;
    while (total_written < data.size()) {
        DWORD chunk = 0;
        if (!WriteFile(h, data.data() + total_written,
                       static_cast<DWORD>(data.size() - total_written), &chunk, nullptr)) {
            CloseHandle(h);
            err = "WriteFile failed";
            return false;
        }
        total_written += chunk;
    }
    CloseHandle(h);
    return true;
}

void print_usage() {
    std::cout
        << "Windows Clipboard PoC (Phase 0)\n"
        << "Usage:\n"
        << "  clip_poc inspect\n"
        << "  clip_poc read-text\n"
        << "  clip_poc write-text <utf8-text>\n"
        << "  clip_poc read-image <output-file>\n"
        << "  clip_poc write-image <input-image-file>\n"
        << "  clip_poc clear\n"
        << "  clip_poc --gui\n";
}

// Minimal Win32 UI window for manual copy/paste compatibility checks (Notepad, Paint, Chrome, Snipping Tool).
constexpr int kBtnInspect = 101;
constexpr int kBtnReadText = 102;
constexpr int kBtnWriteSampleText = 103;
constexpr int kBtnReadImageInfo = 104;
constexpr int kBtnWriteSampleImage = 105;

HWND g_log_edit = nullptr;

void set_gui_log(const std::string& utf8_text) {
    if (g_log_edit != nullptr) {
        std::string crlf;
        crlf.reserve(utf8_text.size() + 32);
        for (std::size_t i = 0; i < utf8_text.size(); ++i) {
            if (utf8_text[i] == '\n' && (i == 0 || utf8_text[i - 1] != '\r')) {
                crlf.push_back('\r');
            }
            crlf.push_back(utf8_text[i]);
        }
        const std::wstring w = utf8_to_wide(crlf);
        SetWindowTextW(g_log_edit, w.c_str());
    }
}

std::string build_inspection_report(HWND hwnd) {
    const auto info = clip_poc::inspect_clipboard(hwnd);
    std::ostringstream oss;
    oss << "Status: " << clip_poc::status_to_string(info.status) << "\n";
    oss << "Canonical logical item: " << clip_poc::logical_kind_to_string(info.canonical_kind) << "\n";
    if (!info.preferred_source_format.empty()) {
        oss << "Preferred source format: " << info.preferred_source_format << "\n";
    }
    oss << "Owner PID: " << info.owner_pid << "\n";
    oss << "Flags: has_text=" << (info.has_text ? "true" : "false")
        << ", has_image=" << (info.has_image ? "true" : "false")
        << ", has_hdrop=" << (info.has_hdrop ? "true" : "false")
        << ", has_both_text_and_image=" << (info.has_both_text_and_image ? "true" : "false") << "\n";
    oss << "Formats (" << info.formats.size() << "):\n";
    for (const auto& f : info.formats) {
        oss << "  - [" << f.format_id << "] " << f.name << " (" << f.byte_size << " bytes)\n";
    }
    if (!info.error.empty()) {
        oss << "Error: " << info.error << "\n";
    }
    return oss.str();
}

std::vector<std::uint8_t> make_sample_png_64x64() {
    clip_poc::DecodedImage img;
    img.width = 64;
    img.height = 64;
    img.bgra_pixels.resize(64ULL * 64ULL * 4ULL);
    for (std::uint32_t y = 0; y < 64; ++y) {
        for (std::uint32_t x = 0; x < 64; ++x) {
            const std::size_t idx = (static_cast<std::size_t>(y) * 64ULL + x) * 4ULL;
            img.bgra_pixels[idx + 0] = static_cast<std::uint8_t>(x * 4);        // B
            img.bgra_pixels[idx + 1] = static_cast<std::uint8_t>(y * 4);        // G
            img.bgra_pixels[idx + 2] = static_cast<std::uint8_t>(255 - x * 3);  // R
            img.bgra_pixels[idx + 3] = ((x + y) % 16 < 8) ? 255 : 180;          // Alpha
        }
    }
    std::vector<std::uint8_t> png;
    std::string err;
    clip_poc::encode_bgra_to_png(img, {}, png, err);
    return png;
}

LRESULT CALLBACK gui_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            CreateWindowExW(0, L"BUTTON", L"Inspect Formats", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                            12, 12, 130, 30, hwnd, reinterpret_cast<HMENU>(kBtnInspect), nullptr, nullptr);
            CreateWindowExW(0, L"BUTTON", L"Read Text", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                            150, 12, 100, 30, hwnd, reinterpret_cast<HMENU>(kBtnReadText), nullptr, nullptr);
            CreateWindowExW(0, L"BUTTON", L"Write Sample Text", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                            258, 12, 135, 30, hwnd, reinterpret_cast<HMENU>(kBtnWriteSampleText), nullptr, nullptr);
            CreateWindowExW(0, L"BUTTON", L"Read Image Info", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                            401, 12, 130, 30, hwnd, reinterpret_cast<HMENU>(kBtnReadImageInfo), nullptr, nullptr);
            CreateWindowExW(0, L"BUTTON", L"Write Sample PNG", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                            539, 12, 140, 30, hwnd, reinterpret_cast<HMENU>(kBtnWriteSampleImage), nullptr, nullptr);

            g_log_edit = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", L"",
                WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                12, 52, 668, 360, hwnd, nullptr, nullptr, nullptr);
            set_gui_log("Phase 0 Windows Clipboard PoC ready (on-demand only, no clipboard listener).\n"
                        "Copy text or image from Notepad/Paint/Chrome/Snipping Tool, then click Inspect Formats.");
            return 0;
        }
        case WM_SIZE: {
            if (g_log_edit != nullptr) {
                const int w = LOWORD(lp);
                const int h = HIWORD(lp);
                MoveWindow(g_log_edit, 12, 52, (w > 24 ? w - 24 : 100), (h > 64 ? h - 64 : 100), TRUE);
            }
            return 0;
        }
        case WM_COMMAND: {
            const int id = LOWORD(wp);
            if (id == kBtnInspect) {
                set_gui_log(build_inspection_report(hwnd));
            } else if (id == kBtnReadText) {
                const auto res = clip_poc::read_clipboard_text(hwnd);
                std::ostringstream oss;
                oss << "Read Text: " << clip_poc::status_to_string(res.status) << "\n";
                if (res.status == clip_poc::ClipboardStatus::Ok) {
                    oss << "UTF-8 bytes: " << res.utf8_text.size() << "\n"
                        << "SHA-256: " << res.sha256_hex << "\n"
                        << "--- Content ---\n" << res.utf8_text;
                } else {
                    oss << "Error: " << res.error;
                }
                set_gui_log(oss.str());
            } else if (id == kBtnWriteSampleText) {
                const std::string sample = "Clipboard Transfer PoC 🚀\r\nTiếng Việt UTF-8 + Emoji 🧑‍💻";
                const auto wr = clip_poc::write_clipboard_text(hwnd, sample);
                set_gui_log("Write Sample Text: " + clip_poc::status_to_string(wr.status) +
                            (wr.error.empty() ? "\nTry Ctrl+V in Notepad or Chrome." : ("\nError: " + wr.error)));
            } else if (id == kBtnReadImageInfo) {
                const auto img = clip_poc::read_clipboard_image(hwnd);
                std::ostringstream oss;
                oss << "Read Image: " << clip_poc::status_to_string(img.status) << "\n";
                if (img.status == clip_poc::ClipboardStatus::Ok) {
                    oss << "Source format: " << img.source_format << "\n"
                        << "Output MIME: " << img.mime_type << "\n"
                        << "Dimensions: " << img.width << "x" << img.height << "\n"
                        << "Payload bytes: " << img.bytes.size() << "\n"
                        << "SHA-256: " << img.sha256_hex;
                } else {
                    oss << "Error: " << img.error;
                }
                set_gui_log(oss.str());
            } else if (id == kBtnWriteSampleImage) {
                const auto png = make_sample_png_64x64();
                const auto wr = clip_poc::write_clipboard_image(hwnd, png);
                std::ostringstream oss;
                oss << "Write Sample PNG (64x64 RGBA): " << clip_poc::status_to_string(wr.status) << "\n";
                if (wr.status == clip_poc::ClipboardStatus::Ok) {
                    oss << "Formats written:";
                    for (const auto& f : wr.formats_written) oss << " " << f;
                    oss << "\nTry Ctrl+V in Paint, Chrome, or Snipping Tool.";
                } else {
                    oss << "Error: " << wr.error;
                }
                set_gui_log(oss.str());
            }
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

int run_gui() {
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = gui_wnd_proc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = L"ClipTransferPocGuiWindow";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        0, L"ClipTransferPocGuiWindow", L"Clipboard Transfer - Phase 0 Windows PoC",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        CW_USEDEFAULT, CW_USEDEFAULT, 710, 465,
        nullptr, nullptr, hinst, nullptr);
    if (hwnd == nullptr) {
        return 1;
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

}  // namespace

int main() {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    int argc_w = 0;
    LPWSTR* argv_w = CommandLineToArgvW(GetCommandLineW(), &argc_w);
    if (argv_w == nullptr || argc_w < 2) {
        print_usage();
        if (argv_w) LocalFree(argv_w);
        return 1;
    }

    const std::string cmd = wide_to_utf8(argv_w[1]);
    if (cmd == "--gui") {
        LocalFree(argv_w);
        return run_gui();
    }

    clip_poc::MessageClipboardWindow owner;
    if (!owner.valid()) {
        std::cerr << "Failed to create hidden message clipboard window\n";
        LocalFree(argv_w);
        return 1;
    }

    int exit_code = 0;
    if (cmd == "inspect") {
        std::cout << build_inspection_report(owner.hwnd());
    } else if (cmd == "read-text") {
        const auto res = clip_poc::read_clipboard_text(owner.hwnd());
        std::cout << "status=" << clip_poc::status_to_string(res.status) << "\n";
        if (res.status == clip_poc::ClipboardStatus::Ok) {
            std::cout << "bytes=" << res.utf8_text.size() << "\n"
                      << "sha256=" << res.sha256_hex << "\n"
                      << "text=" << res.utf8_text << "\n";
        } else {
            std::cerr << "error=" << res.error << "\n";
            exit_code = 2;
        }
    } else if (cmd == "write-text") {
        if (argc_w < 3) {
            std::cerr << "Missing <utf8-text> argument\n";
            exit_code = 1;
        } else {
            const std::string text = wide_to_utf8(argv_w[2]);
            const auto res = clip_poc::write_clipboard_text(owner.hwnd(), text);
            std::cout << "status=" << clip_poc::status_to_string(res.status) << "\n";
            if (res.status != clip_poc::ClipboardStatus::Ok) {
                std::cerr << "error=" << res.error << "\n";
                exit_code = 2;
            }
        }
    } else if (cmd == "read-image") {
        if (argc_w < 3) {
            std::cerr << "Missing <output-file> argument\n";
            exit_code = 1;
        } else {
            const auto res = clip_poc::read_clipboard_image(owner.hwnd());
            std::cout << "status=" << clip_poc::status_to_string(res.status) << "\n";
            if (res.status == clip_poc::ClipboardStatus::Ok) {
                std::string err;
                if (!write_file_bytes(argv_w[2], res.bytes, err)) {
                    std::cerr << "error=" << err << "\n";
                    exit_code = 2;
                } else {
                    std::cout << "sourceFormat=" << res.source_format << "\n"
                              << "mimeType=" << res.mime_type << "\n"
                              << "width=" << res.width << "\n"
                              << "height=" << res.height << "\n"
                              << "bytes=" << res.bytes.size() << "\n"
                              << "sha256=" << res.sha256_hex << "\n";
                }
            } else {
                std::cerr << "error=" << res.error << "\n";
                exit_code = 2;
            }
        }
    } else if (cmd == "write-image") {
        if (argc_w < 3) {
            std::cerr << "Missing <input-image-file> argument\n";
            exit_code = 1;
        } else {
            std::vector<std::uint8_t> bytes;
            std::string err;
            if (!read_file_bytes(argv_w[2], bytes, err)) {
                std::cerr << "error=" << err << "\n";
                exit_code = 2;
            } else {
                const auto res = clip_poc::write_clipboard_image(owner.hwnd(), bytes);
                std::cout << "status=" << clip_poc::status_to_string(res.status) << "\n";
                if (res.status == clip_poc::ClipboardStatus::Ok) {
                    std::cout << "formats=";
                    for (std::size_t i = 0; i < res.formats_written.size(); ++i) {
                        if (i > 0) std::cout << ",";
                        std::cout << res.formats_written[i];
                    }
                    std::cout << "\n";
                } else {
                    std::cerr << "error=" << res.error << "\n";
                    exit_code = 2;
                }
            }
        }
    } else if (cmd == "clear") {
        const auto res = clip_poc::clear_clipboard(owner.hwnd());
        std::cout << "status=" << clip_poc::status_to_string(res.status) << "\n";
        if (res.status != clip_poc::ClipboardStatus::Ok) {
            exit_code = 2;
        }
    } else {
        print_usage();
        exit_code = 1;
    }

    LocalFree(argv_w);
    return exit_code;
}
