#include "clipboard_win.hpp"
#include "sha256_cng.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <cwchar>
#include <utility>

namespace clip_poc {
namespace {

std::string wide_to_utf8(std::wstring_view wide, bool* out_ok = nullptr) {
    if (wide.empty()) {
        if (out_ok) *out_ok = true;
        return {};
    }
    const int needed = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS,
        wide.data(), static_cast<int>(wide.size()),
        nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        if (out_ok) *out_ok = false;
        return {};
    }
    std::string utf8(static_cast<std::size_t>(needed), '\0');
    const int written = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS,
        wide.data(), static_cast<int>(wide.size()),
        utf8.data(), needed, nullptr, nullptr);
    if (written <= 0) {
        if (out_ok) *out_ok = false;
        return {};
    }
    if (out_ok) *out_ok = true;
    return utf8;
}

bool utf8_to_wide(std::string_view utf8, std::wstring& out_wide) {
    out_wide.clear();
    if (utf8.empty()) {
        return true;
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS,
        utf8.data(), static_cast<int>(utf8.size()),
        nullptr, 0);
    if (needed <= 0) {
        return false;
    }
    out_wide.resize(static_cast<std::size_t>(needed));
    const int written = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS,
        utf8.data(), static_cast<int>(utf8.size()),
        out_wide.data(), needed);
    if (written <= 0) {
        out_wide.clear();
        return false;
    }
    return true;
}

class ScopedClipboardLock {
public:
    ScopedClipboardLock(HWND hwnd, const RetryPolicy& retry) {
        const int attempts = (std::max)(1, retry.max_attempts);
        for (int i = 0; i < attempts; ++i) {
            if (OpenClipboard(hwnd)) {
                open_ = true;
                return;
            }
            last_error_ = GetLastError();
            if (i + 1 < attempts && retry.delay_ms > 0) {
                Sleep(retry.delay_ms);
            }
        }
    }

    ~ScopedClipboardLock() {
        if (open_) {
            CloseClipboard();
        }
    }

    ScopedClipboardLock(const ScopedClipboardLock&) = delete;
    ScopedClipboardLock& operator=(const ScopedClipboardLock&) = delete;

    bool is_open() const { return open_; }
    DWORD last_error() const { return last_error_; }

private:
    bool open_ = false;
    DWORD last_error_ = ERROR_SUCCESS;
};

struct ClipboardFormatsCache {
    UINT png = 0;
    UINT image_png = 0;
    UINT webp = 0;
    UINT image_webp = 0;
    UINT jfif = 0;
    UINT image_jpeg = 0;
};

ClipboardFormatsCache get_registered_image_formats() {
    static const ClipboardFormatsCache cache{
        RegisterClipboardFormatW(L"PNG"),
        RegisterClipboardFormatW(L"image/png"),
        RegisterClipboardFormatW(L"WebP"),
        RegisterClipboardFormatW(L"image/webp"),
        RegisterClipboardFormatW(L"JFIF"),
        RegisterClipboardFormatW(L"image/jpeg"),
    };
    return cache;
}

std::string format_name(UINT fmt) {
    switch (fmt) {
        case CF_TEXT: return "CF_TEXT";
        case CF_BITMAP: return "CF_BITMAP";
        case CF_METAFILEPICT: return "CF_METAFILEPICT";
        case CF_SYLK: return "CF_SYLK";
        case CF_DIF: return "CF_DIF";
        case CF_TIFF: return "CF_TIFF";
        case CF_OEMTEXT: return "CF_OEMTEXT";
        case CF_DIB: return "CF_DIB";
        case CF_PALETTE: return "CF_PALETTE";
        case CF_PENDATA: return "CF_PENDATA";
        case CF_RIFF: return "CF_RIFF";
        case CF_WAVE: return "CF_WAVE";
        case CF_UNICODETEXT: return "CF_UNICODETEXT";
        case CF_ENHMETAFILE: return "CF_ENHMETAFILE";
        case CF_HDROP: return "CF_HDROP";
        case CF_LOCALE: return "CF_LOCALE";
        case CF_DIBV5: return "CF_DIBV5";
        default: break;
    }
    std::array<wchar_t, 256> buf{};
    const int len = GetClipboardFormatNameW(fmt, buf.data(), static_cast<int>(buf.size()));
    if (len > 0) {
        bool ok = false;
        std::string utf8 = wide_to_utf8(std::wstring_view(buf.data(), static_cast<std::size_t>(len)), &ok);
        if (ok && !utf8.empty()) {
            return utf8;
        }
    }
    return "FORMAT_" + std::to_string(fmt);
}

bool snapshot_hglobal_format(UINT fmt, std::vector<std::uint8_t>& out_bytes, std::size_t max_bytes) {
    HANDLE handle = GetClipboardData(fmt);
    if (handle == nullptr) {
        return false;
    }
    const SIZE_T size = GlobalSize(handle);
    if (size == 0 || size > max_bytes) {
        return false;
    }
    const void* ptr = GlobalLock(handle);
    if (ptr == nullptr) {
        return false;
    }
    out_bytes.resize(static_cast<std::size_t>(size));
    std::memcpy(out_bytes.data(), ptr, static_cast<std::size_t>(size));
    GlobalUnlock(handle);
    return true;
}

HGLOBAL alloc_moveable_hglobal(std::span<const std::uint8_t> bytes) {
    HGLOBAL h_mem = GlobalAlloc(GMEM_MOVEABLE, bytes.size());
    if (h_mem == nullptr) {
        return nullptr;
    }
    void* dst = GlobalLock(h_mem);
    if (dst == nullptr) {
        GlobalFree(h_mem);
        return nullptr;
    }
    if (!bytes.empty()) {
        std::memcpy(dst, bytes.data(), bytes.size());
    }
    GlobalUnlock(h_mem);
    return h_mem;
}

bool starts_with_png_magic(std::span<const std::uint8_t> b) {
    static constexpr std::array<std::uint8_t, 8> kPngSig{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    return b.size() >= kPngSig.size() && std::equal(kPngSig.begin(), kPngSig.end(), b.begin());
}

bool starts_with_jpeg_magic(std::span<const std::uint8_t> b) {
    return b.size() >= 3 && b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF;
}

bool starts_with_webp_magic(std::span<const std::uint8_t> b) {
    return b.size() >= 12 &&
           std::memcmp(b.data(), "RIFF", 4) == 0 &&
           std::memcmp(b.data() + 8, "WEBP", 4) == 0;
}

enum class ImageSourceChoice { None, Png, ImagePng, Webp, ImageWebp, DibV5, Dib, Jfif, ImageJpeg, Bitmap };

struct SelectedImageFormat {
    ImageSourceChoice choice = ImageSourceChoice::None;
    std::string label;
};

SelectedImageFormat select_canonical_image_format(
    const std::vector<UINT>& enum_order,
    const ClipboardFormatsCache& reg) {
    auto contains = [&enum_order](UINT target) {
        return target != 0 && std::find(enum_order.begin(), enum_order.end(), target) != enum_order.end();
    };
    auto first_of = [&enum_order](UINT a, UINT b) -> UINT {
        for (UINT f : enum_order) {
            if (f == a || f == b) return f;
        }
        return 0;
    };

    if (contains(reg.png)) return {ImageSourceChoice::Png, "PNG"};
    if (contains(reg.image_png)) return {ImageSourceChoice::ImagePng, "image/png"};
    if (contains(reg.webp)) return {ImageSourceChoice::Webp, "WebP"};
    if (contains(reg.image_webp)) return {ImageSourceChoice::ImageWebp, "image/webp"};

    // Between CF_DIBV5 and CF_DIB, pick whichever appears earlier in EnumClipboardFormats:
    // explicitly placed formats enumerate before OS-synthesized formats.
    const UINT first_dib = first_of(CF_DIBV5, CF_DIB);
    if (first_dib == CF_DIBV5) return {ImageSourceChoice::DibV5, "CF_DIBV5"};
    if (first_dib == CF_DIB) return {ImageSourceChoice::Dib, "CF_DIB"};

    if (contains(reg.jfif)) return {ImageSourceChoice::Jfif, "JFIF"};
    if (contains(reg.image_jpeg)) return {ImageSourceChoice::ImageJpeg, "image/jpeg"};
    if (contains(CF_BITMAP)) return {ImageSourceChoice::Bitmap, "CF_BITMAP"};
    return {};
}

enum class ImageSnapshotType { None, Png, Webp, DibV5, Dib, Jpeg };

void populate_inspection_on_open_clipboard(
    const ClipboardFormatsCache& reg,
    std::vector<UINT>& out_enum_order,
    ClipboardInspection& info) {
    out_enum_order.clear();
    UINT fmt = 0;
    while ((fmt = EnumClipboardFormats(fmt)) != 0) {
        out_enum_order.push_back(fmt);
        ClipboardFormatEntry entry;
        entry.format_id = fmt;
        entry.name = format_name(fmt);
        if (fmt == CF_UNICODETEXT || fmt == CF_TEXT || fmt == CF_OEMTEXT ||
            fmt == CF_DIB || fmt == CF_DIBV5 || fmt == CF_HDROP ||
            fmt >= 0xC000) {
            HANDLE h = GetClipboardData(fmt);
            if (h != nullptr) {
                entry.byte_size = static_cast<std::size_t>(GlobalSize(h));
            }
        }
        info.formats.push_back(entry);

        if (fmt == CF_UNICODETEXT) info.has_text = true;
        if (fmt == CF_HDROP) info.has_hdrop = true;
        if (fmt == CF_DIBV5 || fmt == CF_DIB || fmt == CF_BITMAP ||
            (reg.png != 0 && fmt == reg.png) ||
            (reg.image_png != 0 && fmt == reg.image_png) ||
            (reg.webp != 0 && fmt == reg.webp) ||
            (reg.image_webp != 0 && fmt == reg.image_webp) ||
            (reg.jfif != 0 && fmt == reg.jfif) ||
            (reg.image_jpeg != 0 && fmt == reg.image_jpeg)) {
            info.has_image = true;
        }
    }

    if (info.formats.empty()) {
        info.canonical_kind = LogicalKind::Empty;
        info.status = ClipboardStatus::Empty;
        return;
    }

    info.has_both_text_and_image = (info.has_text && info.has_image);
    if (info.has_image && !info.has_text) {
        info.canonical_kind = LogicalKind::Image;
        info.preferred_source_format = select_canonical_image_format(out_enum_order, reg).label;
    } else if (info.has_text) {
        info.canonical_kind = LogicalKind::Text;
        info.preferred_source_format = "CF_UNICODETEXT";
    } else {
        info.canonical_kind = LogicalKind::Unsupported;
        info.status = ClipboardStatus::Unsupported;
    }
}

bool snapshot_text_on_open_clipboard(
    std::size_t max_utf8_bytes,
    std::vector<std::uint8_t>& out_raw_utf16,
    ClipboardTextPayload& out_status_err) {
    if (EnumClipboardFormats(0) == 0) {
        out_status_err.status = ClipboardStatus::Empty;
        out_status_err.error = "Clipboard is empty";
        return false;
    }
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        out_status_err.status = ClipboardStatus::Unsupported;
        out_status_err.error = "CF_UNICODETEXT is not available on clipboard";
        return false;
    }
    HANDLE h_text = GetClipboardData(CF_UNICODETEXT);
    if (h_text == nullptr) {
        out_status_err.status = ClipboardStatus::SystemError;
        out_status_err.error = "GetClipboardData(CF_UNICODETEXT) returned null";
        return false;
    }
    const SIZE_T total_bytes = GlobalSize(h_text);
    if (total_bytes == 0) {
        out_status_err.status = ClipboardStatus::Empty;
        return false;
    }
    if (total_bytes > max_utf8_bytes * 4ULL + 16ULL) {
        out_status_err.status = ClipboardStatus::TooLarge;
        out_status_err.error = "CF_UNICODETEXT buffer exceeds max limit";
        return false;
    }
    const auto* ptr = static_cast<const wchar_t*>(GlobalLock(h_text));
    if (ptr == nullptr) {
        out_status_err.status = ClipboardStatus::SystemError;
        out_status_err.error = "GlobalLock(CF_UNICODETEXT) failed";
        return false;
    }
    const std::size_t max_chars = static_cast<std::size_t>(total_bytes) / sizeof(wchar_t);
    const auto* nul_pos = std::find(ptr, ptr + max_chars, L'\0');
    const std::size_t actual_chars = static_cast<std::size_t>(nul_pos - ptr);
    out_raw_utf16.resize(actual_chars * sizeof(wchar_t));
    if (actual_chars > 0) {
        std::memcpy(out_raw_utf16.data(), ptr, out_raw_utf16.size());
    }
    GlobalUnlock(h_text);
    return true;
}

void finalize_text_snapshot(
    const std::vector<std::uint8_t>& raw_utf16,
    std::size_t max_utf8_bytes,
    ClipboardTextPayload& out) {
    const std::wstring_view wide_view(
        reinterpret_cast<const wchar_t*>(raw_utf16.data()),
        raw_utf16.size() / sizeof(wchar_t));
    bool ok = false;
    out.utf8_text = wide_to_utf8(wide_view, &ok);
    if (!ok) {
        out.status = ClipboardStatus::InvalidPayload;
        out.error = "Invalid UTF-16 sequence in CF_UNICODETEXT";
        out.utf8_text.clear();
        return;
    }
    if (out.utf8_text.size() > max_utf8_bytes) {
        out.status = ClipboardStatus::TooLarge;
        out.error = "UTF-8 text exceeds max_utf8_bytes";
        out.utf8_text.clear();
        return;
    }
    out.sha256_hex = compute_sha256_hex(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(out.utf8_text.data()),
        out.utf8_text.size()));
    out.status = ClipboardStatus::Ok;
}

bool snapshot_image_on_open_clipboard(
    const std::vector<UINT>& enum_order,
    const ClipboardFormatsCache& reg,
    const ImageLimits& limits,
    ImageSnapshotType& out_type,
    std::vector<std::uint8_t>& out_bytes,
    std::string& out_source_fmt) {
    const auto selected = select_canonical_image_format(enum_order, reg);
    const std::uint64_t raw_cap = limits.max_encoded_bytes * 4ULL;
    bool snapped = false;
    switch (selected.choice) {
        case ImageSourceChoice::Png:
            snapped = snapshot_hglobal_format(reg.png, out_bytes, limits.max_encoded_bytes);
            out_type = ImageSnapshotType::Png;
            break;
        case ImageSourceChoice::ImagePng:
            snapped = snapshot_hglobal_format(reg.image_png, out_bytes, limits.max_encoded_bytes);
            out_type = ImageSnapshotType::Png;
            break;
        case ImageSourceChoice::Webp:
            snapped = snapshot_hglobal_format(reg.webp, out_bytes, limits.max_encoded_bytes);
            out_type = ImageSnapshotType::Webp;
            break;
        case ImageSourceChoice::ImageWebp:
            snapped = snapshot_hglobal_format(reg.image_webp, out_bytes, limits.max_encoded_bytes);
            out_type = ImageSnapshotType::Webp;
            break;
        case ImageSourceChoice::DibV5:
            snapped = snapshot_hglobal_format(CF_DIBV5, out_bytes, static_cast<std::size_t>(raw_cap));
            out_type = ImageSnapshotType::DibV5;
            break;
        case ImageSourceChoice::Dib:
            snapped = snapshot_hglobal_format(CF_DIB, out_bytes, static_cast<std::size_t>(raw_cap));
            out_type = ImageSnapshotType::Dib;
            break;
        case ImageSourceChoice::Jfif:
            snapped = snapshot_hglobal_format(reg.jfif, out_bytes, limits.max_encoded_bytes);
            out_type = ImageSnapshotType::Jpeg;
            break;
        case ImageSourceChoice::ImageJpeg:
            snapped = snapshot_hglobal_format(reg.image_jpeg, out_bytes, limits.max_encoded_bytes);
            out_type = ImageSnapshotType::Jpeg;
            break;
        case ImageSourceChoice::Bitmap:
            if (IsClipboardFormatAvailable(CF_DIBV5) &&
                snapshot_hglobal_format(CF_DIBV5, out_bytes, static_cast<std::size_t>(raw_cap))) {
                snapped = true;
                out_type = ImageSnapshotType::DibV5;
            }
            break;
        case ImageSourceChoice::None:
            break;
    }
    out_source_fmt = selected.label;
    return snapped;
}

void finalize_image_snapshot(
    ImageSnapshotType snap_type,
    std::string source_fmt_name,
    std::vector<std::uint8_t>&& snap_bytes,
    const ImageLimits& limits,
    ClipboardImagePayload& out) {
    if (snap_type == ImageSnapshotType::Webp) {
        if (!starts_with_webp_magic(snap_bytes)) {
            out.status = ClipboardStatus::InvalidPayload;
            out.error = "Registered WebP format bytes failed RIFF/WEBP magic check (" + source_fmt_name + ")";
            return;
        }
        out.status = ClipboardStatus::Ok;
        out.source_format = std::move(source_fmt_name);
        out.mime_type = "image/webp";
        out.bytes = std::move(snap_bytes);
        out.sha256_hex = compute_sha256_hex(out.bytes);
        return;
    }

    if (snap_type == ImageSnapshotType::Png || snap_type == ImageSnapshotType::Jpeg) {
        const std::string expected_mime = (snap_type == ImageSnapshotType::Png) ? "image/png" : "image/jpeg";
        const bool magic_ok = (snap_type == ImageSnapshotType::Png)
                                  ? starts_with_png_magic(snap_bytes)
                                  : starts_with_jpeg_magic(snap_bytes);
        if (!magic_ok) {
            out.status = ClipboardStatus::InvalidPayload;
            out.error = "Registered image format bytes failed magic header check (" + source_fmt_name + ")";
            return;
        }

        std::uint32_t w = 0;
        std::uint32_t h = 0;
        std::string detected_mime;
        std::string err;
        if (!validate_encoded_image_metadata(snap_bytes, limits, w, h, detected_mime, err)) {
            out.status = (err.find("limit") != std::string::npos)
                             ? ClipboardStatus::TooLarge
                             : ClipboardStatus::InvalidPayload;
            out.error = err;
            return;
        }
        if (detected_mime != expected_mime) {
            out.status = ClipboardStatus::InvalidPayload;
            out.error = "Image container MIME (" + detected_mime + ") does not match clipboard format " + expected_mime;
            return;
        }

        out.status = ClipboardStatus::Ok;
        out.source_format = std::move(source_fmt_name);
        out.mime_type = expected_mime;
        out.width = w;
        out.height = h;
        out.bytes = std::move(snap_bytes);
        out.sha256_hex = compute_sha256_hex(out.bytes);
        return;
    }

    const EncodedImageResult converted = dib_to_png(snap_bytes, snap_type == ImageSnapshotType::DibV5, limits);
    if (!converted.ok) {
        out.status = (converted.error.find("limit") != std::string::npos ||
                      converted.error.find("cap") != std::string::npos)
                         ? ClipboardStatus::TooLarge
                         : ClipboardStatus::InvalidPayload;
        out.error = converted.error;
        return;
    }

    out.status = ClipboardStatus::Ok;
    out.source_format = std::move(source_fmt_name);
    out.mime_type = "image/png";
    out.width = converted.width;
    out.height = converted.height;
    out.bytes = std::move(converted.bytes);
    out.sha256_hex = compute_sha256_hex(out.bytes);
}

}  // namespace

MessageClipboardWindow::MessageClipboardWindow() {
    static const wchar_t* kClassName = L"ClipTransferPocMessageWindow";
    HINSTANCE hinst = GetModuleHandleW(nullptr);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = hinst;
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);  // Benign if already registered in this process.

    hwnd_ = CreateWindowExW(
        0,
        kClassName,
        L"ClipTransferPocHidden",
        0,
        0, 0, 0, 0,
        HWND_MESSAGE,
        nullptr,
        hinst,
        nullptr);
}

MessageClipboardWindow::~MessageClipboardWindow() {
    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

ClipboardInspection inspect_clipboard(HWND hwnd, const RetryPolicy& retry) {
    ClipboardInspection info;
    if (HWND owner = GetClipboardOwner(); owner != nullptr) {
        GetWindowThreadProcessId(owner, &info.owner_pid);
    }

    ScopedClipboardLock lock(hwnd, retry);
    if (!lock.is_open()) {
        info.status = ClipboardStatus::Locked;
        info.error = "OpenClipboard failed (clipboard locked, lastError=" +
                     std::to_string(lock.last_error()) + ")";
        return info;
    }

    const auto reg = get_registered_image_formats();
    std::vector<UINT> enum_order;
    populate_inspection_on_open_clipboard(reg, enum_order, info);
    return info;
}

ClipboardTextPayload read_clipboard_text(
    HWND hwnd,
    std::size_t max_utf8_bytes,
    const RetryPolicy& retry) {
    ClipboardTextPayload out;
    std::vector<std::uint8_t> raw_utf16;
    {
        ScopedClipboardLock lock(hwnd, retry);
        if (!lock.is_open()) {
            out.status = ClipboardStatus::Locked;
            out.error = "Clipboard is locked by another process";
            return out;
        }
        if (!snapshot_text_on_open_clipboard(max_utf8_bytes, raw_utf16, out)) {
            return out;
        }
    }
    finalize_text_snapshot(raw_utf16, max_utf8_bytes, out);
    return out;
}

ClipboardWriteResult write_clipboard_text(
    HWND hwnd,
    std::string_view utf8_text,
    std::size_t max_utf8_bytes,
    const RetryPolicy& retry) {
    ClipboardWriteResult res;
    if (utf8_text.size() > max_utf8_bytes) {
        res.status = ClipboardStatus::TooLarge;
        res.error = "UTF-8 text exceeds max_utf8_bytes";
        return res;
    }
    if (utf8_text.find('\0') != std::string_view::npos) {
        res.status = ClipboardStatus::InvalidPayload;
        res.error = "UTF-8 text contains embedded NUL byte";
        return res;
    }

    std::wstring wide;
    if (!utf8_to_wide(utf8_text, wide)) {
        res.status = ClipboardStatus::InvalidPayload;
        res.error = "Invalid UTF-8 input";
        return res;
    }

    // Prepare HGLOBAL before opening/emptying clipboard.
    const std::size_t alloc_bytes = (wide.size() + 1ULL) * sizeof(wchar_t);
    std::vector<std::uint8_t> raw_bytes(alloc_bytes, 0);
    if (!wide.empty()) {
        std::memcpy(raw_bytes.data(), wide.data(), wide.size() * sizeof(wchar_t));
    }
    HGLOBAL h_mem = alloc_moveable_hglobal(raw_bytes);
    if (h_mem == nullptr) {
        res.status = ClipboardStatus::SystemError;
        res.error = "GlobalAlloc failed for CF_UNICODETEXT";
        return res;
    }

    ScopedClipboardLock lock(hwnd, retry);
    if (!lock.is_open()) {
        GlobalFree(h_mem);
        res.status = ClipboardStatus::Locked;
        res.error = "Clipboard is locked by another process";
        return res;
    }

    if (!EmptyClipboard()) {
        GlobalFree(h_mem);
        res.status = ClipboardStatus::SystemError;
        res.error = "EmptyClipboard failed";
        return res;
    }

    if (SetClipboardData(CF_UNICODETEXT, h_mem) == nullptr) {
        // Ownership did NOT transfer when SetClipboardData returns nullptr.
        GlobalFree(h_mem);
        res.status = ClipboardStatus::SystemError;
        res.error = "SetClipboardData(CF_UNICODETEXT) failed";
        return res;
    }

    // Ownership transferred to Windows clipboard; must NOT call GlobalFree(h_mem).
    res.status = ClipboardStatus::Ok;
    res.formats_written.push_back("CF_UNICODETEXT");
    return res;
}

ClipboardImagePayload read_clipboard_image(
    HWND hwnd,
    const ImageLimits& limits,
    const RetryPolicy& retry) {
    ClipboardImagePayload out;
    const auto reg = get_registered_image_formats();

    ImageSnapshotType snap_type = ImageSnapshotType::None;
    std::vector<std::uint8_t> snap_bytes;
    std::string source_fmt_name;

    {
        ScopedClipboardLock lock(hwnd, retry);
        if (!lock.is_open()) {
            out.status = ClipboardStatus::Locked;
            out.error = "Clipboard is locked by another process";
            return out;
        }

        std::vector<UINT> enum_order;
        UINT f = 0;
        while ((f = EnumClipboardFormats(f)) != 0) {
            enum_order.push_back(f);
        }
        if (enum_order.empty()) {
            out.status = ClipboardStatus::Empty;
            out.error = "Clipboard is empty";
            return out;
        }

        if (!snapshot_image_on_open_clipboard(
                enum_order, reg, limits, snap_type, snap_bytes, source_fmt_name)) {
            out.status = ClipboardStatus::Unsupported;
            out.error = "No supported image format found on clipboard";
            return out;
        }
    }

    finalize_image_snapshot(snap_type, std::move(source_fmt_name), std::move(snap_bytes), limits, out);
    return out;
}

ClipboardCaptureSnapshot capture_clipboard_once(
    HWND hwnd,
    std::size_t max_utf8_bytes,
    const ImageLimits& limits,
    const RetryPolicy& retry) {
    ClipboardCaptureSnapshot snap;
    const auto reg = get_registered_image_formats();
    ClipboardInspection insp;
    std::vector<UINT> enum_order;
    std::vector<std::uint8_t> raw_bytes;
    ImageSnapshotType img_type = ImageSnapshotType::None;
    std::string img_src_fmt;

    {
        ScopedClipboardLock lock(hwnd, retry);
        if (!lock.is_open()) {
            snap.status = ClipboardStatus::Locked;
            snap.error = "OpenClipboard failed (clipboard locked, lastError=" +
                         std::to_string(lock.last_error()) + ")";
            return snap;
        }

        populate_inspection_on_open_clipboard(reg, enum_order, insp);
        snap.status = insp.status;
        snap.error = insp.error;
        snap.canonical_kind = insp.canonical_kind;

        if (insp.status != ClipboardStatus::Ok) {
            return snap;
        }

        if (insp.canonical_kind == LogicalKind::Image) {
            if (!snapshot_image_on_open_clipboard(
                    enum_order, reg, limits, img_type, raw_bytes, img_src_fmt)) {
                snap.status = ClipboardStatus::Unsupported;
                snap.error = "No supported image format found on clipboard";
                return snap;
            }
        } else if (insp.canonical_kind == LogicalKind::Text) {
            if (!snapshot_text_on_open_clipboard(max_utf8_bytes, raw_bytes, snap.text)) {
                snap.status = snap.text.status;
                snap.error = snap.text.error;
                return snap;
            }
        } else {
            snap.status = ClipboardStatus::Unsupported;
            snap.error = "Clipboard does not contain supported text or image content";
            return snap;
        }
    }

    if (snap.canonical_kind == LogicalKind::Image) {
        finalize_image_snapshot(img_type, std::move(img_src_fmt), std::move(raw_bytes), limits, snap.image);
        snap.status = snap.image.status;
        snap.error = snap.image.error;
    } else if (snap.canonical_kind == LogicalKind::Text) {
        finalize_text_snapshot(raw_bytes, max_utf8_bytes, snap.text);
        snap.status = snap.text.status;
        snap.error = snap.text.error;
    }
    return snap;
}

ClipboardWriteResult write_clipboard_image(
    HWND hwnd,
    std::span<const std::uint8_t> encoded_bytes,
    const ImageLimits& limits,
    const RetryPolicy& retry) {
    ClipboardWriteResult res;
    if (encoded_bytes.empty()) {
        res.status = ClipboardStatus::InvalidPayload;
        res.error = "Empty image bytes";
        return res;
    }
    if (encoded_bytes.size() > limits.max_encoded_bytes) {
        res.status = ClipboardStatus::TooLarge;
        res.error = "Encoded image exceeds max_encoded_bytes";
        return res;
    }

    DecodedImage decoded;
    std::string detected_mime;
    std::string err;
    if (!decode_encoded_image_to_bgra(encoded_bytes, limits, decoded, detected_mime, err)) {
        res.status = (err.find("limit") != std::string::npos)
                         ? ClipboardStatus::TooLarge
                         : ClipboardStatus::InvalidPayload;
        res.error = err;
        return res;
    }

    std::vector<std::uint8_t> png_bytes;
    std::span<const std::uint8_t> png_span;
    if (detected_mime == "image/png" && starts_with_png_magic(encoded_bytes)) {
        png_span = encoded_bytes;
    } else {
        if (!encode_bgra_to_png(decoded, limits, png_bytes, err)) {
            res.status = ClipboardStatus::InvalidPayload;
            res.error = err;
            return res;
        }
        png_span = png_bytes;
    }

    std::vector<std::uint8_t> dibv5_bytes;
    if (!build_cf_dibv5_from_bgra(decoded, dibv5_bytes, err)) {
        res.status = ClipboardStatus::SystemError;
        res.error = err;
        return res;
    }

    std::vector<std::uint8_t> dib24_bytes;
    if (!build_cf_dib24_from_bgra(decoded, dib24_bytes, err)) {
        res.status = ClipboardStatus::SystemError;
        res.error = err;
        return res;
    }

    const auto reg = get_registered_image_formats();

    struct PendingFormat {
        UINT fmt = 0;
        const char* label = "";
        HGLOBAL h_mem = nullptr;
    };
    std::vector<PendingFormat> pending;
    auto cleanup_pending = [&pending]() {
        for (auto& item : pending) {
            if (item.h_mem != nullptr) {
                GlobalFree(item.h_mem);
                item.h_mem = nullptr;
            }
        }
    };

    if (reg.png != 0) {
        HGLOBAL h = alloc_moveable_hglobal(png_span);
        if (h == nullptr) {
            cleanup_pending();
            res.status = ClipboardStatus::SystemError;
            res.error = "GlobalAlloc failed for PNG";
            return res;
        }
        pending.push_back({reg.png, "PNG", h});
    }
    {
        HGLOBAL h = alloc_moveable_hglobal(dibv5_bytes);
        if (h == nullptr) {
            cleanup_pending();
            res.status = ClipboardStatus::SystemError;
            res.error = "GlobalAlloc failed for CF_DIBV5";
            return res;
        }
        pending.push_back({CF_DIBV5, "CF_DIBV5", h});
    }
    {
        HGLOBAL h = alloc_moveable_hglobal(dib24_bytes);
        if (h == nullptr) {
            cleanup_pending();
            res.status = ClipboardStatus::SystemError;
            res.error = "GlobalAlloc failed for CF_DIB";
            return res;
        }
        pending.push_back({CF_DIB, "CF_DIB", h});
    }

    ScopedClipboardLock lock(hwnd, retry);
    if (!lock.is_open()) {
        cleanup_pending();
        res.status = ClipboardStatus::Locked;
        res.error = "Clipboard is locked by another process";
        return res;
    }

    if (!EmptyClipboard()) {
        cleanup_pending();
        res.status = ClipboardStatus::SystemError;
        res.error = "EmptyClipboard failed";
        return res;
    }

    for (auto& item : pending) {
        if (SetClipboardData(item.fmt, item.h_mem) == nullptr) {
            // Item that failed was NOT adopted by system; free remaining un-adopted handles.
            GlobalFree(item.h_mem);
            item.h_mem = nullptr;
            for (auto& rest : pending) {
                if (rest.h_mem != nullptr) {
                    GlobalFree(rest.h_mem);
                    rest.h_mem = nullptr;
                }
            }
            res.status = ClipboardStatus::SystemError;
            res.error = std::string("SetClipboardData failed for ") + item.label;
            return res;
        }
        // Ownership transferred to Windows; clear pointer so we never free it.
        item.h_mem = nullptr;
        res.formats_written.emplace_back(item.label);
    }

    res.status = ClipboardStatus::Ok;
    return res;
}

ClipboardWriteResult clear_clipboard(HWND hwnd, const RetryPolicy& retry) {
    ClipboardWriteResult res;
    ScopedClipboardLock lock(hwnd, retry);
    if (!lock.is_open()) {
        res.status = ClipboardStatus::Locked;
        res.error = "Clipboard is locked";
        return res;
    }
    if (!EmptyClipboard()) {
        res.status = ClipboardStatus::SystemError;
        res.error = "EmptyClipboard failed";
        return res;
    }
    res.status = ClipboardStatus::Ok;
    return res;
}

ClipboardWriteResult write_raw_clipboard_format_for_test(
    HWND hwnd,
    UINT format_id,
    std::span<const std::uint8_t> raw_bytes,
    bool empty_first,
    const RetryPolicy& retry) {
    ClipboardWriteResult res;
    HGLOBAL h_mem = alloc_moveable_hglobal(raw_bytes);
    if (h_mem == nullptr) {
        res.status = ClipboardStatus::SystemError;
        res.error = "GlobalAlloc failed";
        return res;
    }

    ScopedClipboardLock lock(hwnd, retry);
    if (!lock.is_open()) {
        GlobalFree(h_mem);
        res.status = ClipboardStatus::Locked;
        res.error = "Clipboard is locked";
        return res;
    }

    if (empty_first && !EmptyClipboard()) {
        GlobalFree(h_mem);
        res.status = ClipboardStatus::SystemError;
        res.error = "EmptyClipboard failed";
        return res;
    }

    if (SetClipboardData(format_id, h_mem) == nullptr) {
        GlobalFree(h_mem);
        res.status = ClipboardStatus::SystemError;
        res.error = "SetClipboardData failed";
        return res;
    }

    res.status = ClipboardStatus::Ok;
    res.formats_written.push_back(format_name(format_id));
    return res;
}

std::string status_to_string(ClipboardStatus status) {
    switch (status) {
        case ClipboardStatus::Ok: return "OK";
        case ClipboardStatus::Empty: return "EMPTY";
        case ClipboardStatus::Unsupported: return "UNSUPPORTED";
        case ClipboardStatus::Locked: return "LOCKED";
        case ClipboardStatus::InvalidPayload: return "INVALID_PAYLOAD";
        case ClipboardStatus::TooLarge: return "TOO_LARGE";
        case ClipboardStatus::SystemError: return "SYSTEM_ERROR";
    }
    return "UNKNOWN";
}

std::string logical_kind_to_string(LogicalKind kind) {
    switch (kind) {
        case LogicalKind::Empty: return "EMPTY";
        case LogicalKind::Text: return "TEXT";
        case LogicalKind::Image: return "IMAGE";
        case LogicalKind::Unsupported: return "UNSUPPORTED";
    }
    return "UNKNOWN";
}

}  // namespace clip_poc
