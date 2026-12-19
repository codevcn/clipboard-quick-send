#pragma once

#include "image_wic.hpp"

#include <windows.h>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace clip_poc {

enum class ClipboardStatus {
    Ok,
    Empty,
    Unsupported,
    Locked,
    InvalidPayload,
    TooLarge,
    SystemError
};

enum class LogicalKind {
    Empty,
    Text,
    Image,
    Unsupported
};

struct RetryPolicy {
    int max_attempts = 6;
    DWORD delay_ms = 15;
};

struct ClipboardFormatEntry {
    UINT format_id = 0;
    std::string name;
    std::size_t byte_size = 0;
};

struct ClipboardInspection {
    ClipboardStatus status = ClipboardStatus::Ok;
    std::string error;
    DWORD owner_pid = 0;
    bool has_text = false;
    bool has_image = false;
    bool has_hdrop = false;
    bool has_both_text_and_image = false;
    LogicalKind canonical_kind = LogicalKind::Empty;
    std::string preferred_source_format;
    std::vector<ClipboardFormatEntry> formats;
};

struct ClipboardTextPayload {
    ClipboardStatus status = ClipboardStatus::Ok;
    std::string error;
    std::string utf8_text;
    std::string sha256_hex;
};

struct ClipboardImagePayload {
    ClipboardStatus status = ClipboardStatus::Ok;
    std::string error;
    std::string source_format;
    std::string mime_type;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> bytes;
    std::string sha256_hex;
};

struct ClipboardWriteResult {
    ClipboardStatus status = ClipboardStatus::Ok;
    std::string error;
    std::vector<std::string> formats_written;
};

struct ClipboardCaptureSnapshot {
    ClipboardStatus status = ClipboardStatus::Ok;
    std::string error;
    LogicalKind canonical_kind = LogicalKind::Empty;
    ClipboardImagePayload image;
    ClipboardTextPayload text;
};

// Creates and owns a hidden HWND_MESSAGE window for Win32 OpenClipboard/SetClipboardData ownership.
class MessageClipboardWindow {
public:
    MessageClipboardWindow();
    ~MessageClipboardWindow();

    MessageClipboardWindow(const MessageClipboardWindow&) = delete;
    MessageClipboardWindow& operator=(const MessageClipboardWindow&) = delete;

    HWND hwnd() const { return hwnd_; }
    bool valid() const { return hwnd_ != nullptr; }

private:
    HWND hwnd_ = nullptr;
};

ClipboardInspection inspect_clipboard(
    HWND hwnd,
    const RetryPolicy& retry = {});

ClipboardTextPayload read_clipboard_text(
    HWND hwnd,
    std::size_t max_utf8_bytes = 8ULL * 1024ULL * 1024ULL,
    const RetryPolicy& retry = {});

ClipboardWriteResult write_clipboard_text(
    HWND hwnd,
    std::string_view utf8_text,
    std::size_t max_utf8_bytes = 8ULL * 1024ULL * 1024ULL,
    const RetryPolicy& retry = {});

ClipboardImagePayload read_clipboard_image(
    HWND hwnd,
    const ImageLimits& limits = {},
    const RetryPolicy& retry = {});

ClipboardWriteResult write_clipboard_image(
    HWND hwnd,
    std::span<const std::uint8_t> encoded_bytes,
    const ImageLimits& limits = {},
    const RetryPolicy& retry = {});

ClipboardWriteResult clear_clipboard(
    HWND hwnd,
    const RetryPolicy& retry = {});

// Single-lock canonical inspection + raw snapshot (prevents TOCTOU between inspect and read).
ClipboardCaptureSnapshot capture_clipboard_once(
    HWND hwnd,
    std::size_t max_utf8_bytes = 8ULL * 1024ULL * 1024ULL,
    const ImageLimits& limits = {},
    const RetryPolicy& retry = {});

// Helper exposed for Phase 0 testing (writes raw HGLOBAL formats directly).
ClipboardWriteResult write_raw_clipboard_format_for_test(
    HWND hwnd,
    UINT format_id,
    std::span<const std::uint8_t> raw_bytes,
    bool empty_first = true,
    const RetryPolicy& retry = {});

std::string status_to_string(ClipboardStatus status);
std::string logical_kind_to_string(LogicalKind kind);

}  // namespace clip_poc
