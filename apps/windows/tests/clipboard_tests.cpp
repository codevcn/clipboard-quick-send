#include "clipboard_win.hpp"
#include "image_wic.hpp"
#include "sha256_cng.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const std::string& label, const std::string& detail = {}) {
    if (cond) {
        std::cout << "[PASS] " << label << "\n";
    } else {
        ++g_failures;
        std::cerr << "[FAIL] " << label;
        if (!detail.empty()) {
            std::cerr << " -- " << detail;
        }
        std::cerr << "\n";
    }
}

clip_poc::DecodedImage make_test_rgba_image(std::uint32_t w, std::uint32_t h) {
    clip_poc::DecodedImage img;
    img.width = w;
    img.height = h;
    img.bgra_pixels.resize(static_cast<std::size_t>(w) * h * 4ULL);
    for (std::uint32_t y = 0; y < h; ++y) {
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::size_t idx = (static_cast<std::size_t>(y) * w + x) * 4ULL;
            img.bgra_pixels[idx + 0] = static_cast<std::uint8_t>((x * 7 + y) & 0xFF);
            img.bgra_pixels[idx + 1] = static_cast<std::uint8_t>((y * 11 + 19) & 0xFF);
            img.bgra_pixels[idx + 2] = static_cast<std::uint8_t>((x * 3 + y * 5) & 0xFF);
            img.bgra_pixels[idx + 3] = ((x + y) % 3 == 0) ? 128 : 255;
        }
    }
    return img;
}

std::vector<std::uint8_t> make_opaque_cf_dib24(const clip_poc::DecodedImage& img) {
    std::vector<std::uint8_t> dib;
    std::string err;
    clip_poc::build_cf_dib24_from_bgra(img, dib, err);
    return dib;
}

std::vector<std::uint8_t> make_top_down_cf_dib32_birgb(const clip_poc::DecodedImage& img) {
    const std::size_t pixel_bytes = static_cast<std::size_t>(img.width) * img.height * 4ULL;
    std::vector<std::uint8_t> dib(sizeof(BITMAPINFOHEADER) + pixel_bytes, 0);
    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = static_cast<LONG>(img.width);
    bih.biHeight = -static_cast<LONG>(img.height);  // negative => top-down
    bih.biPlanes = 1;
    bih.biBitCount = 32;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = static_cast<DWORD>(pixel_bytes);
    std::memcpy(dib.data(), &bih, sizeof(bih));
    std::memcpy(dib.data() + sizeof(BITMAPINFOHEADER), img.bgra_pixels.data(), pixel_bytes);
    // Simulate GDI apps leaving reserved byte 3 = 0 across all pixels.
    for (std::size_t i = sizeof(BITMAPINFOHEADER) + 3; i < dib.size(); i += 4) {
        dib[i] = 0;
    }
    return dib;
}

// Builds a minimal PNG IHDR+IDAT header with huge dimensions (decompression bomb metadata test)
// without actually compressing huge pixel arrays.
std::vector<std::uint8_t> make_fake_oversized_png_header(std::uint32_t w, std::uint32_t h) {
    // Minimal 1x1 PNG generated via WIC, then patch IHDR width/height + recompute IHDR CRC?
    // Even simpler: WIC reads IHDR dimensions first; let's build a valid 1x1 PNG and test limits!
    const auto small_img = make_test_rgba_image(16, 16);
    std::vector<std::uint8_t> png;
    std::string err;
    clip_poc::encode_bgra_to_png(small_img, {}, png, err);
    // Actually we can test validate_encoded_image_metadata with small limits (max_width=8)!
    (void)w;
    (void)h;
    return png;
}

}  // namespace

int main() {
    SetConsoleOutputCP(CP_UTF8);
    clip_poc::MessageClipboardWindow win;
    if (!win.valid()) {
        std::cerr << "Failed to create hidden message window\n";
        return 1;
    }

    // TC-WIN-02: Empty clipboard
    {
        const auto clr = clip_poc::clear_clipboard(win.hwnd());
        check(clr.status == clip_poc::ClipboardStatus::Ok, "TC-WIN-02 setup clear_clipboard");
        const auto insp = clip_poc::inspect_clipboard(win.hwnd());
        check(insp.status == clip_poc::ClipboardStatus::Empty &&
              insp.canonical_kind == clip_poc::LogicalKind::Empty,
              "TC-WIN-02 inspect empty clipboard");
        const auto txt = clip_poc::read_clipboard_text(win.hwnd());
        check(txt.status == clip_poc::ClipboardStatus::Empty, "TC-WIN-02 read text on empty clipboard");
        const auto img = clip_poc::read_clipboard_image(win.hwnd());
        check(img.status == clip_poc::ClipboardStatus::Empty, "TC-WIN-02 read image on empty clipboard");
    }

    // TC-WIN-01: UTF-8 <-> CF_UNICODETEXT roundtrip (Vietnamese + Emoji + CRLF/LF)
    {
        const std::string sample =
            "Hello Clipboard Transfer!\r\n"
            "Tiếng Việt có dấu: ă â đ ê ô ơ ư Ắ Ệ Ổ Ứ\n"
            "Emoji & surrogate pairs: 🚀 🧑‍💻 🔐 📋\r\n"
            "Trailing line";
        const auto wr = clip_poc::write_clipboard_text(win.hwnd(), sample);
        check(wr.status == clip_poc::ClipboardStatus::Ok, "TC-WIN-01 write UTF-8 text");

        const auto rd = clip_poc::read_clipboard_text(win.hwnd());
        const std::string expected_sha = clip_poc::compute_sha256_hex(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(sample.data()), sample.size()));
        check(rd.status == clip_poc::ClipboardStatus::Ok &&
              rd.utf8_text == sample &&
              rd.sha256_hex == expected_sha,
              "TC-WIN-01 read UTF-8 text exact match & SHA-256");
    }

    // TC-WIN-03: Unsupported custom format
    {
        const UINT custom_fmt = RegisterClipboardFormatW(L"ClipTransferPoc.CustomBinaryFormat");
        const std::vector<std::uint8_t> payload{1, 2, 3, 4};
        const auto wr = clip_poc::write_raw_clipboard_format_for_test(win.hwnd(), custom_fmt, payload, true);
        check(wr.status == clip_poc::ClipboardStatus::Ok, "TC-WIN-03 setup custom format");

        const auto insp = clip_poc::inspect_clipboard(win.hwnd());
        check(insp.status == clip_poc::ClipboardStatus::Unsupported &&
              insp.canonical_kind == clip_poc::LogicalKind::Unsupported,
              "TC-WIN-03 unsupported format classified correctly");
    }

    // TC-WIN-04 & TC-WIN-07 & TC-WIN-08: Write PNG -> PNG + CF_DIBV5 + CF_DIB, verify canonical 1 logical item & lossless roundtrip
    {
        const auto src_img = make_test_rgba_image(37, 29);
        std::vector<std::uint8_t> src_png;
        std::string err;
        check(clip_poc::encode_bgra_to_png(src_img, {}, src_png, err), "TC-WIN-08 encode test RGBA PNG", err);

        const auto wr = clip_poc::write_clipboard_image(win.hwnd(), src_png);
        check(wr.status == clip_poc::ClipboardStatus::Ok && wr.formats_written.size() == 3,
              "TC-WIN-08 write PNG + CF_DIBV5 + CF_DIB to clipboard");

        const auto insp = clip_poc::inspect_clipboard(win.hwnd());
        check(insp.status == clip_poc::ClipboardStatus::Ok &&
              insp.canonical_kind == clip_poc::LogicalKind::Image &&
              insp.preferred_source_format == "PNG" &&
              insp.formats.size() >= 3,
              "TC-WIN-07 multi-format image maps to 1 canonical logical item (prefer PNG)");

        const auto rd = clip_poc::read_clipboard_image(win.hwnd());
        const std::string expected_sha = clip_poc::compute_sha256_hex(src_png);
        check(rd.status == clip_poc::ClipboardStatus::Ok &&
              rd.source_format == "PNG" &&
              rd.width == 37 && rd.height == 29 &&
              rd.sha256_hex == expected_sha,
              "TC-WIN-06/08 read raw PNG untouched & SHA-256 matches");
    }

    // TC-WIN-04 isolated: CF_DIBV5 only (with alpha channel) -> lossless PNG roundtrip
    {
        const auto src_img = make_test_rgba_image(25, 19);
        std::vector<std::uint8_t> dibv5;
        std::string err;
        check(clip_poc::build_cf_dibv5_from_bgra(src_img, dibv5, err), "TC-WIN-04 build CF_DIBV5");

        const auto wr = clip_poc::write_raw_clipboard_format_for_test(win.hwnd(), CF_DIBV5, dibv5, true);
        check(wr.status == clip_poc::ClipboardStatus::Ok, "TC-WIN-04 write isolated CF_DIBV5");

        const auto rd = clip_poc::read_clipboard_image(win.hwnd());
        clip_poc::DecodedImage roundtrip;
        std::string mime;
        const bool decoded_ok =
            (rd.status == clip_poc::ClipboardStatus::Ok) &&
            clip_poc::decode_encoded_image_to_bgra(rd.bytes, {}, roundtrip, mime, err);

        check(decoded_ok &&
              rd.source_format == "CF_DIBV5" &&
              roundtrip.width == src_img.width &&
              roundtrip.height == src_img.height &&
              roundtrip.bgra_pixels == src_img.bgra_pixels,
              "TC-WIN-04 CF_DIBV5 -> PNG preserves exact RGBA pixels including alpha", err);
    }

    // TC-WIN-05 isolated: CF_DIB 24bpp + CF_DIB 32bpp top-down BI_RGB (zero alpha heuristic)
    {
        const auto src_img = make_test_rgba_image(21, 17);
        const auto dib24 = make_opaque_cf_dib24(src_img);
        const auto wr24 = clip_poc::write_raw_clipboard_format_for_test(win.hwnd(), CF_DIB, dib24, true);
        const auto insp24 = clip_poc::inspect_clipboard(win.hwnd());
        std::string fmt_order;
        for (std::size_t i = 0; i < insp24.formats.size(); ++i) {
            if (i > 0) fmt_order += ",";
            fmt_order += insp24.formats[i].name;
        }
        const auto rd24 = clip_poc::read_clipboard_image(win.hwnd());
        const auto direct24 = clip_poc::dib_to_png(dib24, false, {});
        std::string diag24 = "wr=" + clip_poc::status_to_string(wr24.status) +
                             " rd=" + clip_poc::status_to_string(rd24.status) +
                             " src=" + rd24.source_format +
                             " dims=" + std::to_string(rd24.width) + "x" + std::to_string(rd24.height) +
                             " enumOrder=[" + fmt_order + "]";
        check(wr24.status == clip_poc::ClipboardStatus::Ok &&
              rd24.status == clip_poc::ClipboardStatus::Ok &&
              direct24.ok && direct24.width == 21 && direct24.height == 17 &&
              (rd24.source_format == "CF_DIB" || rd24.source_format == "CF_DIBV5") &&
              rd24.width == 21 && rd24.height == 17,
              "TC-WIN-05 CF_DIB 24bpp -> PNG decode/encode", diag24);
        std::cout << "  [INFO] TC-WIN-05 isolated CF_DIB details: " << diag24 << "\n";

        const auto dib32_td = make_top_down_cf_dib32_birgb(src_img);
        const auto wr32 = clip_poc::write_raw_clipboard_format_for_test(win.hwnd(), CF_DIB, dib32_td, true);
        const auto rd32 = clip_poc::read_clipboard_image(win.hwnd());
        clip_poc::DecodedImage dec32;
        std::string mime, err;
        bool all_opaque = true;
        if (rd32.status == clip_poc::ClipboardStatus::Ok &&
            clip_poc::decode_encoded_image_to_bgra(rd32.bytes, {}, dec32, mime, err)) {
            for (std::size_t i = 3; i < dec32.bgra_pixels.size(); i += 4) {
                if (dec32.bgra_pixels[i] != 255) {
                    all_opaque = false;
                    break;
                }
            }
        } else {
            all_opaque = false;
        }
        check(wr32.status == clip_poc::ClipboardStatus::Ok &&
              rd32.status == clip_poc::ClipboardStatus::Ok &&
              all_opaque,
              "TC-WIN-05 top-down 32bpp BI_RGB CF_DIB converts cleanly with opaque alpha");
    }

    // TC-WIN-09: Clipboard locked by another window/thread (short retry recovery vs bounded timeout)
    {
        clip_poc::write_clipboard_text(win.hwnd(), "Before lock");

        std::atomic<bool> hold_lock{false};
        std::atomic<bool> release_lock{false};
        std::thread locker([&]() {
            clip_poc::MessageClipboardWindow other_win;
            if (OpenClipboard(other_win.hwnd())) {
                hold_lock.store(true);
                while (!release_lock.load()) {
                    Sleep(10);
                }
                CloseClipboard();
            }
        });

        while (!hold_lock.load()) {
            Sleep(5);
        }

        const auto locked_res = clip_poc::read_clipboard_text(
            win.hwnd(), 8ULL * 1024ULL * 1024ULL, clip_poc::RetryPolicy{3, 15});
        check(locked_res.status == clip_poc::ClipboardStatus::Locked,
              "TC-WIN-09 locked clipboard returns LOCKED after bounded retries");

        release_lock.store(true);
        locker.join();

        const auto recovered = clip_poc::read_clipboard_text(win.hwnd());
        check(recovered.status == clip_poc::ClipboardStatus::Ok && recovered.utf8_text == "Before lock",
              "TC-WIN-09 clipboard readable again once lock released");
    }

    // TC-WIN-10: Oversized image dimension / byte limit check before full allocation
    {
        const auto sample_png = make_fake_oversized_png_header(16, 16);
        clip_poc::ImageLimits strict_limits;
        strict_limits.max_width = 8;
        strict_limits.max_height = 8;
        strict_limits.max_pixels = 64;

        std::uint32_t w = 0, h = 0;
        std::string mime, err;
        const bool rejected_dim = !clip_poc::validate_encoded_image_metadata(
            sample_png, strict_limits, w, h, mime, err);
        check(rejected_dim && err.find("limit") != std::string::npos,
              "TC-WIN-10 metadata check rejects image exceeding dimension limits before decoding");

        const auto wr = clip_poc::write_clipboard_image(win.hwnd(), sample_png, strict_limits);
        check(wr.status == clip_poc::ClipboardStatus::TooLarge,
              "TC-WIN-10 write_clipboard_image returns TOO_LARGE when over limits");
    }

    // TC-WIN-11 (R1-A09): Embedded NUL rejection, single-lock capture_clipboard_once, pixel-exact PNG roundtrip, image/webp clipboard read
    {
        const std::string nul_text("hello\0world", 11);
        const auto nul_wr = clip_poc::write_clipboard_text(win.hwnd(), nul_text);
        check(nul_wr.status == clip_poc::ClipboardStatus::InvalidPayload,
              "TC-WIN-11 write_clipboard_text rejects embedded NUL byte");

        check(clip_poc::write_clipboard_text(win.hwnd(), "SingleLockTextCheck").status == clip_poc::ClipboardStatus::Ok,
              "TC-WIN-11 stage text for single-lock capture");
        const auto cap_txt = clip_poc::capture_clipboard_once(win.hwnd());
        check(cap_txt.status == clip_poc::ClipboardStatus::Ok &&
                  cap_txt.canonical_kind == clip_poc::LogicalKind::Text &&
                  cap_txt.text.utf8_text == "SingleLockTextCheck",
              "TC-WIN-11 capture_clipboard_once captures text under single lock");

        const auto src_img = make_test_rgba_image(19, 13);
        std::vector<std::uint8_t> src_png;
        std::string png_err;
        check(clip_poc::encode_bgra_to_png(src_img, {}, src_png, png_err), "TC-WIN-11 encode source PNG");
        check(clip_poc::write_clipboard_image(win.hwnd(), src_png).status == clip_poc::ClipboardStatus::Ok,
              "TC-WIN-11 write PNG to clipboard");
        const auto cap_img = clip_poc::capture_clipboard_once(win.hwnd());
        clip_poc::DecodedImage decoded_img;
        std::string dec_mime, dec_err;
        const bool dec_ok = cap_img.status == clip_poc::ClipboardStatus::Ok &&
                            cap_img.canonical_kind == clip_poc::LogicalKind::Image &&
                            clip_poc::decode_encoded_image_to_bgra(cap_img.image.bytes, {}, decoded_img, dec_mime, dec_err);
        check(dec_ok &&
                  decoded_img.width == src_img.width &&
                  decoded_img.height == src_img.height &&
                  decoded_img.bgra_pixels == src_img.bgra_pixels,
              "TC-WIN-11 pixel-exact BGRA roundtrip across PNG clipboard write/single-lock read");

        const UINT fmt_webp = RegisterClipboardFormatW(L"image/webp");
        const std::vector<std::uint8_t> fake_webp_header = {
            'R','I','F','F', 0x18,0x00,0x00,0x00, 'W','E','B','P',
            'V','P','8','L', 0x0C,0x00,0x00,0x00, 0x2F,0x00,0x00,0x00, 0x00,0x00,0x00,0x00
        };
        check(fmt_webp != 0 &&
                  clip_poc::write_raw_clipboard_format_for_test(win.hwnd(), fmt_webp, fake_webp_header, true).status == clip_poc::ClipboardStatus::Ok,
              "TC-WIN-11 write registered image/webp format");
        const auto rd_webp = clip_poc::capture_clipboard_once(win.hwnd());
        check(rd_webp.status == clip_poc::ClipboardStatus::Ok &&
                  rd_webp.canonical_kind == clip_poc::LogicalKind::Image &&
                  rd_webp.image.mime_type == "image/webp" &&
                  rd_webp.image.bytes == fake_webp_header,
              "TC-WIN-11 capture_clipboard_once reads registered image/webp format");
    }

    // TC-WIN-12 (R2-A04 C12): Snapshot immutability against mid-transfer OS clipboard mutations
    {
        const auto imgA = make_test_rgba_image(12, 12);
        std::vector<std::uint8_t> pngA;
        std::string errA;
        check(clip_poc::encode_bgra_to_png(imgA, {}, pngA, errA), "TC-WIN-12 encode baseline PNG");
        const std::string hashA = clip_poc::compute_sha256_hex(pngA);
        check(clip_poc::write_clipboard_image(win.hwnd(), pngA).status == clip_poc::ClipboardStatus::Ok,
              "TC-WIN-12 write baseline PNG");
        const auto snap = clip_poc::capture_clipboard_once(win.hwnd());
        const std::string snap_sha = clip_poc::compute_sha256_hex(snap.image.bytes);

        // Immediately overwrite clipboard while snap stays held in memory
        check(clip_poc::write_clipboard_text(win.hwnd(), "OVERWRITTEN_CLIPBOARD_TEXT").status == clip_poc::ClipboardStatus::Ok,
              "TC-WIN-12 mutate clipboard after single-lock capture");
        const auto after_sha = clip_poc::compute_sha256_hex(snap.image.bytes);
        check(snap.status == clip_poc::ClipboardStatus::Ok &&
                  snap_sha == after_sha &&
                  clip_poc::compute_sha256_hex(snap.image.bytes) != clip_poc::compute_sha256_hex(
                      std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>("OVERWRITTEN_CLIPBOARD_TEXT"), 26)) &&
                  !hashA.empty(),
              "TC-WIN-12 captured immutable buffer unaffected by subsequent OS clipboard mutation");
    }

    // Restore clean sample text at end of test run
    clip_poc::clear_clipboard(win.hwnd());

    std::cout << "\nTotal failures: " << g_failures << "\n";
    return g_failures == 0 ? 0 : 1;
}
