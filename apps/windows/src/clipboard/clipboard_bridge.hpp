#pragma once

#include "clipboard_win.hpp"
#include "image_wic.hpp"
#include "protocol/protocol_types.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace clipqs::clipboard {

struct CapturedClipboardItem {
    bool ok = false;
    std::string error_code;
    std::string error_message;
    clipqs::protocol::ItemKind kind = clipqs::protocol::ItemKind::Text;
    std::string mime_type;
    std::string text_utf8;                   // Populated when kind == Text
    std::vector<std::uint8_t> encoded_bytes; // Populated when kind == Image
    std::string sha256_hex;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::string source_format;
};

struct ClipboardApplyResult {
    bool ok = false;
    std::string error_code;
    std::string error_message;
    std::vector<std::string> formats_written;
};

// Dedicated STA COM/HWND_MESSAGE owner thread for safe Win32 Clipboard + WIC operations
// called from UI or networking threads without creating clipboard listeners.
class ClipboardBridge {
public:
    explicit ClipboardBridge(const clipqs::protocol::ProtocolLimits& limits = {});
    ~ClipboardBridge();

    ClipboardBridge(const ClipboardBridge&) = delete;
    ClipboardBridge& operator=(const ClipboardBridge&) = delete;

    // On-demand read of current Windows clipboard -> always yields 1 canonical item (Image > Text).
    CapturedClipboardItem capture_current_clipboard();

    // Validates encoded image header (PNG/JPEG/WebP) without full decode.
    bool validate_image_header_file(
        const std::filesystem::path& file_path,
        std::string_view expected_mime,
        std::string& out_error_code,
        std::string& out_error_message);

    // Writes UTF-8 text synchronously via OpenClipboard/EmptyClipboard/SetClipboardData(CF_UNICODETEXT).
    ClipboardApplyResult apply_text(std::string_view utf8_text);

    // Validates, decodes (WIC or libwebp), and writes PNG + CF_DIBV5 + CF_DIB to Windows clipboard.
    ClipboardApplyResult apply_encoded_image(
        std::span<const std::uint8_t> encoded_bytes,
        std::string_view expected_mime);

    // Reads bounded temp file and applies encoded image to Windows clipboard.
    ClipboardApplyResult apply_encoded_image_file(
        const std::filesystem::path& file_path,
        std::string_view expected_mime);

    // Reads bounded UTF-8 text file (> 32 KiB) and writes CF_UNICODETEXT to Windows clipboard.
    ClipboardApplyResult apply_text_file(const std::filesystem::path& file_path);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace clipqs::clipboard
