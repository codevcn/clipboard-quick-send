#include "image_wic.hpp"

#include <windows.h>
#include <wincodec.h>
#include <objbase.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <vector>

namespace clip_poc {
namespace {

template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { reset(); }

    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;

    ComPtr(ComPtr&& other) noexcept : ptr_(other.ptr_) { other.ptr_ = nullptr; }
    ComPtr& operator=(ComPtr&& other) noexcept {
        if (this != &other) {
            reset();
            ptr_ = other.ptr_;
            other.ptr_ = nullptr;
        }
        return *this;
    }

    void reset(T* p = nullptr) {
        if (ptr_ != nullptr) {
            ptr_->Release();
        }
        ptr_ = p;
    }

    T* get() const { return ptr_; }
    T* operator->() const { return ptr_; }
    T** put() {
        reset();
        return &ptr_;
    }
    explicit operator bool() const { return ptr_ != nullptr; }

private:
    T* ptr_ = nullptr;
};

class ScopedComInit {
public:
    ScopedComInit() {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (SUCCEEDED(hr)) {
            should_uninit_ = true;
            ok_ = true;
        } else if (hr == RPC_E_CHANGED_MODE) {
            // Thread already initialized COM in another apartment mode; usable without uninit.
            ok_ = true;
        } else {
            ok_ = false;
        }
    }

    ~ScopedComInit() {
        if (should_uninit_) {
            CoUninitialize();
        }
    }

    bool ok() const { return ok_; }

private:
    bool ok_ = false;
    bool should_uninit_ = false;
};

bool check_dimensions(
    std::uint32_t width,
    std::uint32_t height,
    const ImageLimits& limits,
    std::string& out_error) {
    if (width == 0 || height == 0) {
        out_error = "Image has zero width or height";
        return false;
    }
    if (width > limits.max_width || height > limits.max_height) {
        out_error = "Image dimensions exceed configured limit (" +
                    std::to_string(width) + "x" + std::to_string(height) + ")";
        return false;
    }
    const std::uint64_t pixels = static_cast<std::uint64_t>(width) * height;
    if (pixels > limits.max_pixels) {
        out_error = "Image pixel count exceeds configured limit (" +
                    std::to_string(pixels) + " pixels)";
        return false;
    }
    if (pixels > (std::numeric_limits<std::size_t>::max)() / 4ULL) {
        out_error = "Image pixel buffer overflows size_t";
        return false;
    }
    return true;
}

std::string mime_from_container_guid(const GUID& guid) {
    if (IsEqualGUID(guid, GUID_ContainerFormatPng)) return "image/png";
    if (IsEqualGUID(guid, GUID_ContainerFormatJpeg)) return "image/jpeg";
    if (IsEqualGUID(guid, GUID_ContainerFormatBmp)) return "image/bmp";
    if (IsEqualGUID(guid, GUID_ContainerFormatGif)) return "image/gif";
    if (IsEqualGUID(guid, GUID_ContainerFormatTiff)) return "image/tiff";
    if (IsEqualGUID(guid, GUID_ContainerFormatWmp)) return "image/vnd.ms-photo";
#ifdef GUID_ContainerFormatWebp
    if (IsEqualGUID(guid, GUID_ContainerFormatWebp)) return "image/webp";
#endif
    return "application/octet-stream";
}

bool create_wic_factory(ComPtr<IWICImagingFactory>& out_factory, std::string& out_error) {
    HRESULT hr = CoCreateInstance(
        CLSID_WICImagingFactory,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(out_factory.put()));
    if (FAILED(hr)) {
        out_error = "CoCreateInstance(CLSID_WICImagingFactory) failed";
        return false;
    }
    return true;
}

bool create_decoder_from_memory(
    IWICImagingFactory* factory,
    std::span<const std::uint8_t> bytes,
    ComPtr<IWICBitmapDecoder>& out_decoder,
    std::string& out_error) {
    if (bytes.empty()) {
        out_error = "Empty image byte buffer";
        return false;
    }
    if (bytes.size() > (std::numeric_limits<DWORD>::max)()) {
        out_error = "Image buffer exceeds DWORD length";
        return false;
    }

    ComPtr<IWICStream> stream;
    HRESULT hr = factory->CreateStream(stream.put());
    if (FAILED(hr)) {
        out_error = "IWICImagingFactory::CreateStream failed";
        return false;
    }

    hr = stream->InitializeFromMemory(
        const_cast<BYTE*>(bytes.data()),
        static_cast<DWORD>(bytes.size()));
    if (FAILED(hr)) {
        out_error = "IWICStream::InitializeFromMemory failed";
        return false;
    }

    hr = factory->CreateDecoderFromStream(
        stream.get(),
        nullptr,
        WICDecodeMetadataCacheOnDemand,
        out_decoder.put());
    if (FAILED(hr)) {
        out_error = "IWICImagingFactory::CreateDecoderFromStream failed";
        return false;
    }
    return true;
}

std::uint8_t extract_masked_channel(std::uint32_t pixel, std::uint32_t mask) {
    if (mask == 0) {
        return 0;
    }
    const unsigned shift = static_cast<unsigned>(std::countr_zero(mask));
    const std::uint32_t shifted = (pixel & mask) >> shift;
    const std::uint32_t max_val = mask >> shift;
    if (max_val == 0) {
        return 0;
    }
    if (max_val == 255) {
        return static_cast<std::uint8_t>(shifted);
    }
    return static_cast<std::uint8_t>((static_cast<std::uint64_t>(shifted) * 255ULL + max_val / 2ULL) / max_val);
}

bool try_parse_uncompressed_dib_to_bgra(
    std::span<const std::uint8_t> dib,
    const ImageLimits& limits,
    DecodedImage& out_image,
    bool& out_handled,
    std::string& out_error) {
    out_handled = false;
    if (dib.size() < sizeof(BITMAPINFOHEADER)) {
        out_error = "DIB buffer smaller than BITMAPINFOHEADER";
        return false;
    }

    BITMAPINFOHEADER bih{};
    std::memcpy(&bih, dib.data(), sizeof(bih));

    if (bih.biSize < sizeof(BITMAPINFOHEADER) || bih.biSize > dib.size()) {
        out_error = "Invalid DIB header size";
        return false;
    }
    if (bih.biPlanes != 1) {
        out_error = "Unsupported DIB biPlanes";
        return false;
    }

    // Only handle 24bpp BI_RGB and 32bpp BI_RGB/BI_BITFIELDS directly; let WIC handle indexed/16bpp/RLE.
    const bool is_24_rgb = (bih.biBitCount == 24 && bih.biCompression == BI_RGB);
    const bool is_32_rgb_or_bitfields =
        (bih.biBitCount == 32 && (bih.biCompression == BI_RGB || bih.biCompression == BI_BITFIELDS));
    if (!is_24_rgb && !is_32_rgb_or_bitfields) {
        return true;  // Not handled directly; caller falls back to WIC BMP decoder.
    }

    if (bih.biWidth <= 0 || bih.biHeight == 0 || bih.biHeight == (std::numeric_limits<LONG>::min)()) {
        out_error = "Invalid DIB dimensions";
        return false;
    }

    const std::uint32_t width = static_cast<std::uint32_t>(bih.biWidth);
    const bool top_down = (bih.biHeight < 0);
    const std::uint32_t height = static_cast<std::uint32_t>(top_down ? -bih.biHeight : bih.biHeight);

    if (!check_dimensions(width, height, limits, out_error)) {
        out_handled = true;
        return false;
    }

    std::size_t pixel_offset = bih.biSize;
    std::uint32_t r_mask = 0x00FF0000u;
    std::uint32_t g_mask = 0x0000FF00u;
    std::uint32_t b_mask = 0x000000FFu;
    std::uint32_t a_mask = 0x00000000u;
    bool has_explicit_alpha_mask = false;

    if (bih.biSize == sizeof(BITMAPINFOHEADER) && bih.biCompression == BI_BITFIELDS) {
        if (dib.size() < pixel_offset + 12) {
            out_error = "Truncated BI_BITFIELDS masks in CF_DIB";
            out_handled = true;
            return false;
        }
        std::memcpy(&r_mask, dib.data() + pixel_offset, 4);
        std::memcpy(&g_mask, dib.data() + pixel_offset + 4, 4);
        std::memcpy(&b_mask, dib.data() + pixel_offset + 8, 4);
        pixel_offset += 12;
    } else if (bih.biSize >= sizeof(BITMAPV4HEADER)) {
        BITMAPV4HEADER v4{};
        std::memcpy(&v4, dib.data(), sizeof(v4));
        if (bih.biCompression == BI_BITFIELDS) {
            r_mask = v4.bV4RedMask;
            g_mask = v4.bV4GreenMask;
            b_mask = v4.bV4BlueMask;
        }
        if (v4.bV4AlphaMask != 0) {
            a_mask = v4.bV4AlphaMask;
            has_explicit_alpha_mask = true;
        }
    }

    if (bih.biClrUsed != 0) {
        const std::uint64_t palette_bytes = static_cast<std::uint64_t>(bih.biClrUsed) * 4ULL;
        if (palette_bytes > dib.size() - pixel_offset) {
            out_error = "Truncated DIB color table";
            out_handled = true;
            return false;
        }
        pixel_offset += static_cast<std::size_t>(palette_bytes);
    }

    if (bih.biSize >= sizeof(BITMAPV5HEADER)) {
        BITMAPV5HEADER v5{};
        std::memcpy(&v5, dib.data(), sizeof(v5));
        if (v5.bV5ProfileData == pixel_offset && v5.bV5ProfileSize > 0) {
            if (v5.bV5ProfileSize > dib.size() - pixel_offset) {
                out_error = "Truncated DIBV5 color profile";
                out_handled = true;
                return false;
            }
            pixel_offset += static_cast<std::size_t>(v5.bV5ProfileSize);
        }
    }

    const std::uint64_t row_bits = static_cast<std::uint64_t>(width) * bih.biBitCount;
    const std::uint64_t src_stride = ((row_bits + 31ULL) / 32ULL) * 4ULL;
    const std::uint64_t required_pixel_bytes = src_stride * height;
    if (required_pixel_bytes > dib.size() - pixel_offset) {
        out_error = "Truncated DIB pixel buffer";
        out_handled = true;
        return false;
    }

    out_image.width = width;
    out_image.height = height;
    out_image.bgra_pixels.resize(static_cast<std::size_t>(width) * height * 4ULL);

    const std::uint8_t* src_base = dib.data() + pixel_offset;
    const std::size_t dst_stride = static_cast<std::size_t>(width) * 4ULL;
    bool any_nonzero_alpha = false;

    for (std::uint32_t y = 0; y < height; ++y) {
        const std::uint32_t src_y = top_down ? y : (height - 1u - y);
        const std::uint8_t* src_row = src_base + static_cast<std::size_t>(src_y) * static_cast<std::size_t>(src_stride);
        std::uint8_t* dst_row = out_image.bgra_pixels.data() + static_cast<std::size_t>(y) * dst_stride;

        if (is_24_rgb) {
            for (std::uint32_t x = 0; x < width; ++x) {
                dst_row[x * 4 + 0] = src_row[x * 3 + 0];
                dst_row[x * 4 + 1] = src_row[x * 3 + 1];
                dst_row[x * 4 + 2] = src_row[x * 3 + 2];
                dst_row[x * 4 + 3] = 255;
            }
        } else {
            const bool standard_bgra_masks =
                (r_mask == 0x00FF0000u && g_mask == 0x0000FF00u && b_mask == 0x000000FFu &&
                 (!has_explicit_alpha_mask || a_mask == 0xFF000000u));
            if (standard_bgra_masks) {
                std::memcpy(dst_row, src_row, dst_stride);
                if (!has_explicit_alpha_mask) {
                    for (std::uint32_t x = 0; x < width; ++x) {
                        if (dst_row[x * 4 + 3] != 0) {
                            any_nonzero_alpha = true;
                            break;
                        }
                    }
                }
            } else {
                for (std::uint32_t x = 0; x < width; ++x) {
                    std::uint32_t px = 0;
                    std::memcpy(&px, src_row + x * 4, 4);
                    dst_row[x * 4 + 0] = extract_masked_channel(px, b_mask);
                    dst_row[x * 4 + 1] = extract_masked_channel(px, g_mask);
                    dst_row[x * 4 + 2] = extract_masked_channel(px, r_mask);
                    if (has_explicit_alpha_mask) {
                        dst_row[x * 4 + 3] = extract_masked_channel(px, a_mask);
                    } else {
                        const std::uint8_t a = static_cast<std::uint8_t>((px >> 24) & 0xFFu);
                        if (a != 0) any_nonzero_alpha = true;
                        dst_row[x * 4 + 3] = a;
                    }
                }
            }
        }
    }

    // In CF_DIB (BITMAPINFOHEADER) 32bpp BI_RGB, Win32 defines byte 3 as unused (often 0x00).
    // If no explicit alpha mask was provided and every pixel has alpha == 0, treat as opaque.
    if (is_32_rgb_or_bitfields && !has_explicit_alpha_mask && !any_nonzero_alpha) {
        for (std::size_t i = 3; i < out_image.bgra_pixels.size(); i += 4) {
            out_image.bgra_pixels[i] = 255;
        }
    }

    out_handled = true;
    return true;
}

}  // namespace

bool inspect_wic_decoder_metadata(
    IWICBitmapDecoder* decoder,
    const ImageLimits& limits,
    std::uint32_t& out_width,
    std::uint32_t& out_height,
    std::string& out_mime_type,
    std::string& out_error) {
    GUID container_guid{};
    if (FAILED(decoder->GetContainerFormat(&container_guid))) {
        out_error = "IWICBitmapDecoder::GetContainerFormat failed";
        return false;
    }
    out_mime_type = mime_from_container_guid(container_guid);

    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, frame.put()))) {
        out_error = "IWICBitmapDecoder::GetFrame(0) failed";
        return false;
    }

    UINT w = 0;
    UINT h = 0;
    if (FAILED(frame->GetSize(&w, &h))) {
        out_error = "IWICBitmapFrameDecode::GetSize failed";
        return false;
    }

    out_width = w;
    out_height = h;
    return check_dimensions(out_width, out_height, limits, out_error);
}

bool validate_encoded_image_metadata(
    std::span<const std::uint8_t> encoded_bytes,
    const ImageLimits& limits,
    std::uint32_t& out_width,
    std::uint32_t& out_height,
    std::string& out_mime_type,
    std::string& out_error) {
    if (encoded_bytes.empty()) {
        out_error = "Encoded image is empty";
        return false;
    }
    if (encoded_bytes.size() > limits.max_encoded_bytes) {
        out_error = "Encoded image exceeds max_encoded_bytes limit";
        return false;
    }

    ScopedComInit com;
    if (!com.ok()) {
        out_error = "CoInitializeEx failed";
        return false;
    }

    ComPtr<IWICImagingFactory> factory;
    if (!create_wic_factory(factory, out_error)) {
        return false;
    }

    ComPtr<IWICBitmapDecoder> decoder;
    if (!create_decoder_from_memory(factory.get(), encoded_bytes, decoder, out_error)) {
        return false;
    }

    return inspect_wic_decoder_metadata(
        decoder.get(), limits, out_width, out_height, out_mime_type, out_error);
}

bool validate_encoded_image_file_metadata(
    const std::filesystem::path& file_path,
    const ImageLimits& limits,
    std::uint32_t& out_width,
    std::uint32_t& out_height,
    std::string& out_mime_type,
    std::string& out_error) {
    std::error_code ec;
    const std::uint64_t sz = std::filesystem::file_size(file_path, ec);
    if (ec || sz == 0) {
        out_error = "Encoded image file is missing or empty";
        return false;
    }
    if (sz > limits.max_encoded_bytes) {
        out_error = "Encoded image exceeds max_encoded_bytes limit";
        return false;
    }

    ScopedComInit com;
    if (!com.ok()) {
        out_error = "CoInitializeEx failed";
        return false;
    }

    ComPtr<IWICImagingFactory> factory;
    if (!create_wic_factory(factory, out_error)) {
        return false;
    }

    ComPtr<IWICBitmapDecoder> decoder;
    const std::wstring wide_path = file_path.wstring();
    const HRESULT hr = factory->CreateDecoderFromFilename(
        wide_path.c_str(),
        nullptr,
        GENERIC_READ,
        WICDecodeMetadataCacheOnDemand,
        decoder.put());
    if (FAILED(hr) || !decoder) {
        out_error = "IWICImagingFactory::CreateDecoderFromFilename failed";
        return false;
    }

    return inspect_wic_decoder_metadata(
        decoder.get(), limits, out_width, out_height, out_mime_type, out_error);
}

bool decode_encoded_image_to_bgra(
    std::span<const std::uint8_t> encoded_bytes,
    const ImageLimits& limits,
    DecodedImage& out_image,
    std::string& out_mime_type,
    std::string& out_error) {
    if (encoded_bytes.empty()) {
        out_error = "Encoded image is empty";
        return false;
    }
    if (encoded_bytes.size() > limits.max_encoded_bytes) {
        out_error = "Encoded image exceeds max_encoded_bytes limit";
        return false;
    }

    ScopedComInit com;
    if (!com.ok()) {
        out_error = "CoInitializeEx failed";
        return false;
    }

    ComPtr<IWICImagingFactory> factory;
    if (!create_wic_factory(factory, out_error)) {
        return false;
    }

    ComPtr<IWICBitmapDecoder> decoder;
    if (!create_decoder_from_memory(factory.get(), encoded_bytes, decoder, out_error)) {
        return false;
    }

    GUID container_guid{};
    if (FAILED(decoder->GetContainerFormat(&container_guid))) {
        out_error = "IWICBitmapDecoder::GetContainerFormat failed";
        return false;
    }
    out_mime_type = mime_from_container_guid(container_guid);

    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, frame.put()))) {
        out_error = "IWICBitmapDecoder::GetFrame(0) failed";
        return false;
    }

    UINT w = 0;
    UINT h = 0;
    if (FAILED(frame->GetSize(&w, &h))) {
        out_error = "IWICBitmapFrameDecode::GetSize failed";
        return false;
    }
    if (!check_dimensions(w, h, limits, out_error)) {
        return false;
    }

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(converter.put()))) {
        out_error = "CreateFormatConverter failed";
        return false;
    }

    HRESULT hr = converter->Initialize(
        frame.get(),
        GUID_WICPixelFormat32bppBGRA,
        WICBitmapDitherTypeNone,
        nullptr,
        0.0,
        WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) {
        out_error = "IWICFormatConverter::Initialize(32bppBGRA) failed";
        return false;
    }

    const UINT stride = w * 4u;
    const std::size_t buf_size = static_cast<std::size_t>(stride) * h;
    out_image.width = w;
    out_image.height = h;
    out_image.bgra_pixels.resize(buf_size);

    hr = converter->CopyPixels(
        nullptr,
        stride,
        static_cast<UINT>(buf_size),
        out_image.bgra_pixels.data());
    if (FAILED(hr)) {
        out_error = "IWICFormatConverter::CopyPixels failed";
        out_image = {};
        return false;
    }
    return true;
}

bool encode_bgra_to_png(
    const DecodedImage& image,
    const ImageLimits& limits,
    std::vector<std::uint8_t>& out_png,
    std::string& out_error) {
    if (!check_dimensions(image.width, image.height, limits, out_error)) {
        return false;
    }
    const std::size_t expected_bytes = static_cast<std::size_t>(image.width) * image.height * 4ULL;
    if (image.bgra_pixels.size() != expected_bytes) {
        out_error = "BGRA pixel buffer size mismatch";
        return false;
    }

    ScopedComInit com;
    if (!com.ok()) {
        out_error = "CoInitializeEx failed";
        return false;
    }

    ComPtr<IWICImagingFactory> factory;
    if (!create_wic_factory(factory, out_error)) {
        return false;
    }

    ComPtr<IStream> mem_stream;
    HRESULT hr = CreateStreamOnHGlobal(nullptr, TRUE, mem_stream.put());
    if (FAILED(hr)) {
        out_error = "CreateStreamOnHGlobal failed";
        return false;
    }

    ComPtr<IWICBitmapEncoder> encoder;
    hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put());
    if (FAILED(hr)) {
        out_error = "CreateEncoder(PNG) failed";
        return false;
    }

    hr = encoder->Initialize(mem_stream.get(), WICBitmapEncoderNoCache);
    if (FAILED(hr)) {
        out_error = "IWICBitmapEncoder::Initialize failed";
        return false;
    }

    ComPtr<IWICBitmapFrameEncode> frame;
    hr = encoder->CreateNewFrame(frame.put(), nullptr);
    if (FAILED(hr)) {
        out_error = "IWICBitmapEncoder::CreateNewFrame failed";
        return false;
    }

    hr = frame->Initialize(nullptr);
    if (FAILED(hr)) {
        out_error = "IWICBitmapFrameEncode::Initialize failed";
        return false;
    }

    hr = frame->SetSize(image.width, image.height);
    if (FAILED(hr)) {
        out_error = "IWICBitmapFrameEncode::SetSize failed";
        return false;
    }

    WICPixelFormatGUID pixel_format = GUID_WICPixelFormat32bppBGRA;
    hr = frame->SetPixelFormat(&pixel_format);
    if (FAILED(hr)) {
        out_error = "IWICBitmapFrameEncode::SetPixelFormat failed";
        return false;
    }

    // PNG supports 32bpp BGRA directly; verify WIC accepted 32bpp BGRA (or 32bpp RGBA/BGR).
    if (!IsEqualGUID(pixel_format, GUID_WICPixelFormat32bppBGRA)) {
        out_error = "WIC PNG encoder negotiated unexpected pixel format";
        return false;
    }

    const UINT stride = image.width * 4u;
    hr = frame->WritePixels(
        image.height,
        stride,
        static_cast<UINT>(image.bgra_pixels.size()),
        const_cast<BYTE*>(image.bgra_pixels.data()));
    if (FAILED(hr)) {
        out_error = "IWICBitmapFrameEncode::WritePixels failed";
        return false;
    }

    if (FAILED(frame->Commit())) {
        out_error = "IWICBitmapFrameEncode::Commit failed";
        return false;
    }
    if (FAILED(encoder->Commit())) {
        out_error = "IWICBitmapEncoder::Commit failed";
        return false;
    }

    STATSTG stat{};
    if (FAILED(mem_stream->Stat(&stat, STATFLAG_NONAME))) {
        out_error = "IStream::Stat failed";
        return false;
    }
    const std::uint64_t stream_size = stat.cbSize.QuadPart;
    if (stream_size == 0 || stream_size > limits.max_encoded_bytes) {
        out_error = "Encoded PNG size invalid or exceeds max_encoded_bytes";
        return false;
    }

    HGLOBAL h_mem = nullptr;
    if (FAILED(GetHGlobalFromStream(mem_stream.get(), &h_mem)) || h_mem == nullptr) {
        out_error = "GetHGlobalFromStream failed";
        return false;
    }

    const void* locked = GlobalLock(h_mem);
    if (locked == nullptr) {
        out_error = "GlobalLock on PNG memory stream failed";
        return false;
    }
    out_png.resize(static_cast<std::size_t>(stream_size));
    std::memcpy(out_png.data(), locked, out_png.size());
    GlobalUnlock(h_mem);
    return true;
}

EncodedImageResult dib_to_png(
    std::span<const std::uint8_t> dib_bytes,
    bool /*expect_v5*/,
    const ImageLimits& limits) {
    EncodedImageResult result;
    if (dib_bytes.empty()) {
        result.error = "Empty DIB buffer";
        return result;
    }
    if (dib_bytes.size() > limits.max_encoded_bytes * 4ULL) {
        // Uncompressed DIB can be larger than PNG; still apply an upper sanity cap.
        result.error = "Raw DIB buffer exceeds upper memory safety cap";
        return result;
    }

    DecodedImage decoded;
    bool handled = false;
    if (!try_parse_uncompressed_dib_to_bgra(dib_bytes, limits, decoded, handled, result.error)) {
        return result;
    }

    if (!handled) {
        // Fallback for indexed/16bpp/RLE DIBs: wrap with BITMAPFILEHEADER and let WIC BMP decoder handle it.
        if (dib_bytes.size() < sizeof(BITMAPINFOHEADER)) {
            result.error = "DIB buffer smaller than BITMAPINFOHEADER";
            return result;
        }
        BITMAPINFOHEADER bih{};
        std::memcpy(&bih, dib_bytes.data(), sizeof(bih));
        if (bih.biSize < sizeof(BITMAPINFOHEADER) || bih.biSize > dib_bytes.size()) {
            result.error = "Invalid DIB biSize";
            return result;
        }

        std::uint64_t color_entries = bih.biClrUsed;
        if (color_entries == 0 && bih.biBitCount <= 8) {
            color_entries = 1ULL << bih.biBitCount;
        }
        std::uint64_t mask_bytes = 0;
        if (bih.biSize == sizeof(BITMAPINFOHEADER) && bih.biCompression == BI_BITFIELDS) {
            mask_bytes = 12;
        }
        const std::uint64_t header_plus_palette =
            sizeof(BITMAPFILEHEADER) + static_cast<std::uint64_t>(bih.biSize) +
            mask_bytes + color_entries * 4ULL;
        const std::uint64_t total_size = sizeof(BITMAPFILEHEADER) + dib_bytes.size();
        if (total_size > (std::numeric_limits<DWORD>::max)() || header_plus_palette > total_size) {
            result.error = "Invalid DIB header offset or size";
            return result;
        }

        std::vector<std::uint8_t> bmp_file(static_cast<std::size_t>(total_size));
        BITMAPFILEHEADER bfh{};
        bfh.bfType = 0x4D42;  // 'BM'
        bfh.bfSize = static_cast<DWORD>(total_size);
        bfh.bfOffBits = static_cast<DWORD>(header_plus_palette);
        std::memcpy(bmp_file.data(), &bfh, sizeof(bfh));
        std::memcpy(bmp_file.data() + sizeof(bfh), dib_bytes.data(), dib_bytes.size());

        std::string detected_mime;
        if (!decode_encoded_image_to_bgra(bmp_file, limits, decoded, detected_mime, result.error)) {
            return result;
        }
    }

    if (!encode_bgra_to_png(decoded, limits, result.bytes, result.error)) {
        return result;
    }

    result.ok = true;
    result.mime_type = "image/png";
    result.width = decoded.width;
    result.height = decoded.height;
    return result;
}

bool build_cf_dibv5_from_bgra(
    const DecodedImage& image,
    std::vector<std::uint8_t>& out_dibv5,
    std::string& out_error) {
    if (image.width == 0 || image.height == 0) {
        out_error = "Invalid image dimensions";
        return false;
    }
    const std::size_t expected_bytes = static_cast<std::size_t>(image.width) * image.height * 4ULL;
    if (image.bgra_pixels.size() != expected_bytes) {
        out_error = "BGRA buffer size mismatch";
        return false;
    }

    const std::size_t row_bytes = static_cast<std::size_t>(image.width) * 4ULL;
    const std::size_t total_size = sizeof(BITMAPV5HEADER) + expected_bytes;
    out_dibv5.assign(total_size, 0);

    BITMAPV5HEADER hdr{};
    hdr.bV5Size = sizeof(BITMAPV5HEADER);
    hdr.bV5Width = static_cast<LONG>(image.width);
    hdr.bV5Height = static_cast<LONG>(image.height);  // positive => bottom-up, standard for Win32 clipboard
    hdr.bV5Planes = 1;
    hdr.bV5BitCount = 32;
    hdr.bV5Compression = BI_BITFIELDS;
    hdr.bV5SizeImage = static_cast<DWORD>(expected_bytes);
    hdr.bV5RedMask = 0x00FF0000u;
    hdr.bV5GreenMask = 0x0000FF00u;
    hdr.bV5BlueMask = 0x000000FFu;
    hdr.bV5AlphaMask = 0xFF000000u;
    hdr.bV5CSType = 0x73524742u;  // LCS_sRGB ('sRGB') without -Wmultichar warning
    hdr.bV5Intent = LCS_GM_IMAGES;
    std::memcpy(out_dibv5.data(), &hdr, sizeof(hdr));

    std::uint8_t* dst = out_dibv5.data() + sizeof(BITMAPV5HEADER);
    for (std::uint32_t y = 0; y < image.height; ++y) {
        const std::uint32_t src_y = image.height - 1u - y;
        std::memcpy(
            dst + static_cast<std::size_t>(y) * row_bytes,
            image.bgra_pixels.data() + static_cast<std::size_t>(src_y) * row_bytes,
            row_bytes);
    }
    return true;
}

bool build_cf_dib24_from_bgra(
    const DecodedImage& image,
    std::vector<std::uint8_t>& out_dib,
    std::string& out_error) {
    if (image.width == 0 || image.height == 0) {
        out_error = "Invalid image dimensions";
        return false;
    }
    const std::size_t expected_bytes = static_cast<std::size_t>(image.width) * image.height * 4ULL;
    if (image.bgra_pixels.size() != expected_bytes) {
        out_error = "BGRA buffer size mismatch";
        return false;
    }

    const std::size_t dst_stride = ((static_cast<std::size_t>(image.width) * 3ULL + 3ULL) / 4ULL) * 4ULL;
    const std::size_t pixel_bytes = dst_stride * image.height;
    out_dib.assign(sizeof(BITMAPINFOHEADER) + pixel_bytes, 0);

    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = static_cast<LONG>(image.width);
    bih.biHeight = static_cast<LONG>(image.height);  // bottom-up
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = static_cast<DWORD>(pixel_bytes);
    std::memcpy(out_dib.data(), &bih, sizeof(bih));

    std::uint8_t* dst = out_dib.data() + sizeof(BITMAPINFOHEADER);
    const std::size_t src_stride = static_cast<std::size_t>(image.width) * 4ULL;
    for (std::uint32_t y = 0; y < image.height; ++y) {
        const std::uint32_t src_y = image.height - 1u - y;
        const std::uint8_t* src_row = image.bgra_pixels.data() + static_cast<std::size_t>(src_y) * src_stride;
        std::uint8_t* dst_row = dst + static_cast<std::size_t>(y) * dst_stride;
        for (std::uint32_t x = 0; x < image.width; ++x) {
            const std::uint8_t b = src_row[x * 4 + 0];
            const std::uint8_t g = src_row[x * 4 + 1];
            const std::uint8_t r = src_row[x * 4 + 2];
            const std::uint8_t a = src_row[x * 4 + 3];
            // Composite over white background for legacy 24bpp CF_DIB consumers without alpha support.
            dst_row[x * 3 + 0] = static_cast<std::uint8_t>((b * a + 255u * (255u - a) + 127u) / 255u);
            dst_row[x * 3 + 1] = static_cast<std::uint8_t>((g * a + 255u * (255u - a) + 127u) / 255u);
            dst_row[x * 3 + 2] = static_cast<std::uint8_t>((r * a + 255u * (255u - a) + 127u) / 255u);
        }
    }
    return true;
}

}  // namespace clip_poc
