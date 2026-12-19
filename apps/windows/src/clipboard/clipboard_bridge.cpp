#include "clipboard/clipboard_bridge.hpp"

#include "clipboard/webp_codec.hpp"
#include "protocol/protocol_codec.hpp"
#include "security/crypto_win.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>

#include <array>
#include <condition_variable>
#include <fstream>
#include <future>
#include <mutex>
#include <queue>
#include <thread>

namespace clipqs::clipboard {
namespace {

std::string map_clip_status_to_error_code(clip_poc::ClipboardStatus st, bool for_write) {
    switch (st) {
        case clip_poc::ClipboardStatus::Empty:
            return "ERR_CLIPBOARD_EMPTY";
        case clip_poc::ClipboardStatus::Locked:
            return "ERR_CLIPBOARD_LOCKED";
        case clip_poc::ClipboardStatus::TooLarge:
            return "ERR_PAYLOAD_TOO_LARGE";
        case clip_poc::ClipboardStatus::Unsupported:
            return "ERR_UNSUPPORTED_MIME";
        case clip_poc::ClipboardStatus::InvalidPayload:
            return "ERR_MALFORMED_MESSAGE";
        case clip_poc::ClipboardStatus::SystemError:
            return for_write ? "ERR_CLIPBOARD_WRITE_FAILED" : "ERR_INTERNAL";
        case clip_poc::ClipboardStatus::Ok:
            return {};
    }
    return for_write ? "ERR_CLIPBOARD_WRITE_FAILED" : "ERR_INTERNAL";
}

bool is_valid_utf8(std::string_view s) {
    if (s.empty()) {
        return true;
    }
    const int ret = MultiByteToWideChar(
        CP_UTF8,
        MB_ERR_INVALID_CHARS,
        s.data(),
        static_cast<int>(s.size()),
        nullptr,
        0);
    return ret > 0;
}

bool read_file_exact(
    const std::filesystem::path& path,
    std::uint64_t max_bytes,
    std::vector<std::uint8_t>& out,
    std::string& out_error_code,
    std::string& out_error_message) {
    std::error_code ec;
    const std::uint64_t sz = std::filesystem::file_size(path, ec);
    if (ec) {
        out_error_code = "ERR_INTERNAL";
        out_error_message = "Failed to stat temp payload file";
        return false;
    }
    if (sz > max_bytes) {
        out_error_code = "ERR_PAYLOAD_TOO_LARGE";
        out_error_message = "Payload file exceeds protocol limit";
        return false;
    }
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        out_error_code = "ERR_INTERNAL";
        out_error_message = "Failed to open temp payload file";
        return false;
    }
    out.resize(static_cast<std::size_t>(sz));
    if (sz > 0 && !ifs.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(sz))) {
        out_error_code = "ERR_INTERNAL";
        out_error_message = "Failed to read temp payload file";
        return false;
    }
    return true;
}

}  // namespace

struct ClipboardBridge::Impl {
    clipqs::protocol::ProtocolLimits limits;
    clip_poc::ImageLimits image_limits;
    clip_poc::RetryPolicy retry_policy{8, 15};

    std::mutex mutex;
    std::condition_variable cv;
    bool stopping = false;
    std::queue<std::function<void()>> tasks;
    std::thread worker;
    bool ready = false;

    explicit Impl(const clipqs::protocol::ProtocolLimits& l) : limits(l) {
        image_limits.max_encoded_bytes = limits.max_image_encoded_bytes;
        image_limits.max_width = limits.max_image_width;
        image_limits.max_height = limits.max_image_height;
        image_limits.max_pixels = limits.max_image_pixels;

        worker = std::thread([this]() { run_sta_loop(); });
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [this]() { return ready; });
    }

    ~Impl() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
        }
        cv.notify_all();
        if (worker.joinable()) {
            worker.join();
        }
    }

    template <typename Fn>
    auto dispatch(Fn&& fn) -> decltype(fn(HWND{})) {
        using Ret = decltype(fn(HWND{}));
        auto prom = std::make_shared<std::promise<Ret>>();
        auto fut = prom->get_future();
        {
            std::lock_guard<std::mutex> lock(mutex);
            tasks.push([this, f = std::forward<Fn>(fn), prom]() mutable {
                try {
                    prom->set_value(f(owner_hwnd));
                } catch (...) {
                    prom->set_exception(std::current_exception());
                }
            });
        }
        cv.notify_one();
        return fut.get();
    }

    HWND owner_hwnd = nullptr;

    void run_sta_loop() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        clip_poc::MessageClipboardWindow msg_win;
        {
            std::lock_guard<std::mutex> lock(mutex);
            owner_hwnd = msg_win.hwnd();
            ready = true;
        }
        cv.notify_all();

        while (true) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lock(mutex);
                cv.wait(lock, [this]() { return stopping || !tasks.empty(); });
                if (stopping && tasks.empty()) {
                    break;
                }
                task = std::move(tasks.front());
                tasks.pop();
            }
            if (task) {
                task();
            }
        }

        owner_hwnd = nullptr;
        if (SUCCEEDED(hr)) {
            CoUninitialize();
        }
    }
};

ClipboardBridge::ClipboardBridge(const clipqs::protocol::ProtocolLimits& limits)
    : impl_(std::make_unique<Impl>(limits)) {}

ClipboardBridge::~ClipboardBridge() = default;

CapturedClipboardItem ClipboardBridge::capture_current_clipboard() {
    return impl_->dispatch([this](HWND hwnd) -> CapturedClipboardItem {
        CapturedClipboardItem out;
        auto snap = clip_poc::capture_clipboard_once(
            hwnd,
            static_cast<std::size_t>(impl_->limits.max_text_utf8_bytes),
            impl_->image_limits,
            impl_->retry_policy);
        if (snap.status != clip_poc::ClipboardStatus::Ok) {
            out.error_code = map_clip_status_to_error_code(snap.status, false);
            out.error_message = snap.error;
            return out;
        }

        if (snap.canonical_kind == clip_poc::LogicalKind::Image) {
            if (snap.image.mime_type == "image/webp") {
                std::uint32_t w = 0;
                std::uint32_t h = 0;
                bool animated = false;
                std::string webp_err;
                if (!validate_webp_metadata(
                        snap.image.bytes, impl_->image_limits, w, h, animated, webp_err)) {
                    out.error_code = animated
                                         ? "ERR_UNSUPPORTED_MIME"
                                         : (webp_err.find("limit") != std::string::npos
                                                ? "ERR_IMAGE_BOUNDS_EXCEEDED"
                                                : "ERR_MALFORMED_MESSAGE");
                    out.error_message = webp_err;
                    return out;
                }
                snap.image.width = w;
                snap.image.height = h;
            }
            out.ok = true;
            out.kind = clipqs::protocol::ItemKind::Image;
            out.mime_type = snap.image.mime_type;
            out.width = snap.image.width;
            out.height = snap.image.height;
            out.source_format = snap.image.source_format;
            out.encoded_bytes = std::move(snap.image.bytes);
            out.sha256_hex = std::move(snap.image.sha256_hex);
            return out;
        }

        if (snap.canonical_kind == clip_poc::LogicalKind::Text) {
            out.ok = true;
            out.kind = clipqs::protocol::ItemKind::Text;
            out.mime_type = "text/plain";
            out.text_utf8 = std::move(snap.text.utf8_text);
            out.sha256_hex = std::move(snap.text.sha256_hex);
            return out;
        }

        out.error_code = "ERR_UNSUPPORTED_MIME";
        out.error_message = "Clipboard does not contain supported text or image content";
        return out;
    });
}

bool ClipboardBridge::validate_image_header_file(
    const std::filesystem::path& file_path,
    std::string_view expected_mime,
    std::string& out_error_code,
    std::string& out_error_message) {
    if (!clipqs::protocol::is_supported_mime(clipqs::protocol::ItemKind::Image, expected_mime)) {
        out_error_code = "ERR_UNSUPPORTED_MIME";
        out_error_message = "Unsupported image MIME type";
        return false;
    }

    std::error_code ec;
    const std::uint64_t sz = std::filesystem::file_size(file_path, ec);
    if (ec || sz == 0 || sz > impl_->image_limits.max_encoded_bytes) {
        out_error_code = sz > impl_->image_limits.max_encoded_bytes ? "ERR_PAYLOAD_TOO_LARGE" : "ERR_MALFORMED_MESSAGE";
        out_error_message = "Invalid image file size";
        return false;
    }

    // Read only first 16 bytes for magic signature verification before decoding container headers.
    std::array<std::uint8_t, 16> magic{};
    std::size_t magic_len = 0;
    {
        std::ifstream ifs(file_path, std::ios::binary);
        if (!ifs.is_open()) {
            out_error_code = "ERR_INTERNAL";
            out_error_message = "Failed to open staged image file";
            return false;
        }
        ifs.read(reinterpret_cast<char*>(magic.data()), static_cast<std::streamsize>(magic.size()));
        magic_len = static_cast<std::size_t>(ifs.gcount());
    }
    const auto magic_span = std::span<const std::uint8_t>(magic.data(), magic_len);
    const bool is_webp_magic = looks_like_webp(magic_span);
    const bool is_png_magic = magic_len >= 8 &&
        magic[0] == 0x89 && magic[1] == 'P' && magic[2] == 'N' && magic[3] == 'G' &&
        magic[4] == '\r' && magic[5] == '\n' && magic[6] == 0x1A && magic[7] == '\n';
    const bool is_jpeg_magic = magic_len >= 3 &&
        magic[0] == 0xFF && magic[1] == 0xD8 && magic[2] == 0xFF;

    if (expected_mime == "image/webp") {
        if (!is_webp_magic) {
            out_error_code = "ERR_UNSUPPORTED_MIME";
            out_error_message = "Image bytes do not match declared MIME type image/webp";
            return false;
        }
        std::uint32_t w = 0;
        std::uint32_t h = 0;
        bool animated = false;
        if (!validate_webp_file_metadata(file_path, impl_->image_limits, w, h, animated, out_error_message)) {
            if (animated) {
                out_error_code = "ERR_UNSUPPORTED_MIME";
            } else if (out_error_message.find("limit") != std::string::npos ||
                       out_error_message.find("exceed") != std::string::npos) {
                out_error_code = "ERR_IMAGE_BOUNDS_EXCEEDED";
            } else {
                out_error_code = "ERR_MALFORMED_MESSAGE";
            }
            return false;
        }
        return true;
    }

    if ((expected_mime == "image/png" && !is_png_magic) ||
        (expected_mime == "image/jpeg" && !is_jpeg_magic)) {
        out_error_code = "ERR_UNSUPPORTED_MIME";
        out_error_message = "Image container header does not match declared MIME type " + std::string(expected_mime);
        return false;
    }

    return impl_->dispatch([&](HWND) -> bool {
        std::uint32_t w = 0;
        std::uint32_t h = 0;
        std::string detected_mime;
        std::string err;
        if (!clip_poc::validate_encoded_image_file_metadata(
                file_path, impl_->image_limits, w, h, detected_mime, err)) {
            if (err.find("exceed") != std::string::npos || err.find("pixel") != std::string::npos ||
                err.find("Dimension") != std::string::npos) {
                out_error_code = "ERR_IMAGE_BOUNDS_EXCEEDED";
            } else {
                out_error_code = "ERR_MALFORMED_MESSAGE";
            }
            out_error_message = err;
            return false;
        }
        if (detected_mime != expected_mime) {
            out_error_code = "ERR_UNSUPPORTED_MIME";
            out_error_message = "Decoded container MIME (" + detected_mime +
                                ") does not match declared " + std::string(expected_mime);
            return false;
        }
        return true;
    });
}

ClipboardApplyResult ClipboardBridge::apply_text(std::string_view utf8_text) {
    ClipboardApplyResult res;
    if (utf8_text.size() > impl_->limits.max_text_utf8_bytes) {
        res.error_code = "ERR_PAYLOAD_TOO_LARGE";
        res.error_message = "Text exceeds 8 MiB UTF-8 limit";
        return res;
    }
    if (utf8_text.find('\0') != std::string_view::npos || !is_valid_utf8(utf8_text)) {
        res.error_code = "ERR_MALFORMED_MESSAGE";
        res.error_message = "Invalid UTF-8 text payload (or embedded NUL byte)";
        return res;
    }
    return impl_->dispatch([&](HWND hwnd) -> ClipboardApplyResult {
        ClipboardApplyResult out;
        const auto wr = clip_poc::write_clipboard_text(
            hwnd,
            utf8_text,
            static_cast<std::size_t>(impl_->limits.max_text_utf8_bytes),
            impl_->retry_policy);
        if (wr.status != clip_poc::ClipboardStatus::Ok) {
            out.error_code = map_clip_status_to_error_code(wr.status, true);
            out.error_message = wr.error;
            return out;
        }
        out.ok = true;
        out.formats_written = wr.formats_written;
        return out;
    });
}

ClipboardApplyResult ClipboardBridge::apply_encoded_image(
    std::span<const std::uint8_t> encoded_bytes,
    std::string_view expected_mime) {
    ClipboardApplyResult res;
    if (!clipqs::protocol::is_supported_mime(clipqs::protocol::ItemKind::Image, expected_mime)) {
        res.error_code = "ERR_UNSUPPORTED_MIME";
        res.error_message = "Unsupported image MIME type";
        return res;
    }
    if (encoded_bytes.size() > impl_->image_limits.max_encoded_bytes) {
        res.error_code = "ERR_PAYLOAD_TOO_LARGE";
        res.error_message = "Encoded image exceeds 50 MiB limit";
        return res;
    }

    return impl_->dispatch([&](HWND hwnd) -> ClipboardApplyResult {
        ClipboardApplyResult out;
        std::vector<std::uint8_t> png_transcoded;
        std::span<const std::uint8_t> wic_ready = encoded_bytes;

        if (expected_mime == "image/webp" || looks_like_webp(encoded_bytes)) {
            clip_poc::DecodedImage decoded;
            std::string err;
            if (!decode_webp_to_bgra(encoded_bytes, impl_->image_limits, decoded, err)) {
                out.error_code = err.find("Animated") != std::string::npos
                                     ? "ERR_UNSUPPORTED_MIME"
                                     : (err.find("exceed") != std::string::npos ? "ERR_IMAGE_BOUNDS_EXCEEDED"
                                                                                : "ERR_MALFORMED_MESSAGE");
                out.error_message = err;
                return out;
            }
            if (!clip_poc::encode_bgra_to_png(decoded, impl_->image_limits, png_transcoded, err)) {
                out.error_code = "ERR_INTERNAL";
                out.error_message = "Failed transcoding WebP to PNG for Windows clipboard: " + err;
                return out;
            }
            wic_ready = png_transcoded;
        }

        const auto wr = clip_poc::write_clipboard_image(
            hwnd,
            wic_ready,
            impl_->image_limits,
            impl_->retry_policy);
        if (wr.status != clip_poc::ClipboardStatus::Ok) {
            out.error_code = map_clip_status_to_error_code(wr.status, true);
            out.error_message = wr.error;
            return out;
        }
        out.ok = true;
        out.formats_written = wr.formats_written;
        return out;
    });
}

ClipboardApplyResult ClipboardBridge::apply_encoded_image_file(
    const std::filesystem::path& file_path,
    std::string_view expected_mime) {
    ClipboardApplyResult res;
    std::vector<std::uint8_t> bytes;
    if (!read_file_exact(
            file_path,
            impl_->image_limits.max_encoded_bytes,
            bytes,
            res.error_code,
            res.error_message)) {
        return res;
    }
    return apply_encoded_image(bytes, expected_mime);
}

ClipboardApplyResult ClipboardBridge::apply_text_file(const std::filesystem::path& file_path) {
    ClipboardApplyResult res;
    std::vector<std::uint8_t> bytes;
    if (!read_file_exact(
            file_path,
            impl_->limits.max_text_utf8_bytes,
            bytes,
            res.error_code,
            res.error_message)) {
        return res;
    }
    std::string_view sv(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return apply_text(sv);
}

}  // namespace clipqs::clipboard
