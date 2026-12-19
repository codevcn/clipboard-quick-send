#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace clip_poc {

struct ImageLimits {
    std::uint64_t max_encoded_bytes = 50ULL * 1024ULL * 1024ULL;  // 50 MiB
    std::uint32_t max_width = 16384;
    std::uint32_t max_height = 16384;
    std::uint64_t max_pixels = 64000000ULL;  // 64 MP
};

struct DecodedImage {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    // Top-down 32bpp BGRA (4 bytes per pixel, stride = width * 4).
    std::vector<std::uint8_t> bgra_pixels;
};

struct EncodedImageResult {
    bool ok = false;
    std::string error;
    std::string mime_type;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> bytes;
};

// Inspects encoded image header (PNG/JPEG/WebP/BMP/GIF) via WIC without allocating full pixel buffers.
bool validate_encoded_image_metadata(
    std::span<const std::uint8_t> encoded_bytes,
    const ImageLimits& limits,
    std::uint32_t& out_width,
    std::uint32_t& out_height,
    std::string& out_mime_type,
    std::string& out_error);

// Inspects encoded image file header directly via WIC stream without loading full file into RAM.
bool validate_encoded_image_file_metadata(
    const std::filesystem::path& file_path,
    const ImageLimits& limits,
    std::uint32_t& out_width,
    std::uint32_t& out_height,
    std::string& out_mime_type,
    std::string& out_error);

// Decodes an encoded image (PNG/JPEG/WebP/BMP) to top-down 32bpp BGRA after enforcing limits.
bool decode_encoded_image_to_bgra(
    std::span<const std::uint8_t> encoded_bytes,
    const ImageLimits& limits,
    DecodedImage& out_image,
    std::string& out_mime_type,
    std::string& out_error);

// Encodes top-down 32bpp BGRA pixels to lossless PNG via WIC.
bool encode_bgra_to_png(
    const DecodedImage& image,
    const ImageLimits& limits,
    std::vector<std::uint8_t>& out_png,
    std::string& out_error);

// Converts CF_DIB or CF_DIBV5 clipboard bytes into lossless PNG via direct header validation + WIC.
EncodedImageResult dib_to_png(
    std::span<const std::uint8_t> dib_bytes,
    bool expect_v5,
    const ImageLimits& limits);

// Builds a CF_DIBV5 (32bpp BGRA with sRGB + alpha masks) buffer from top-down 32bpp BGRA pixels.
bool build_cf_dibv5_from_bgra(
    const DecodedImage& image,
    std::vector<std::uint8_t>& out_dibv5,
    std::string& out_error);

// Builds a legacy-compatible CF_DIB (24bpp BI_RGB composited over white) buffer from top-down BGRA pixels.
bool build_cf_dib24_from_bgra(
    const DecodedImage& image,
    std::vector<std::uint8_t>& out_dib,
    std::string& out_error);

}  // namespace clip_poc
