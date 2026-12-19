#pragma once

#include "image_wic.hpp"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>

namespace clipqs::clipboard {

bool looks_like_webp(std::span<const std::uint8_t> bytes);

// Validates WebP bitstream header (dimensions + static-only check) without allocating pixel buffers.
bool validate_webp_metadata(
    std::span<const std::uint8_t> encoded_bytes,
    const clip_poc::ImageLimits& limits,
    std::uint32_t& out_width,
    std::uint32_t& out_height,
    bool& out_is_animated,
    std::string& out_error);

// Validates WebP file header using bounded prefix read without loading 50 MiB file into RAM.
bool validate_webp_file_metadata(
    const std::filesystem::path& file_path,
    const clip_poc::ImageLimits& limits,
    std::uint32_t& out_width,
    std::uint32_t& out_height,
    bool& out_is_animated,
    std::string& out_error);

// Decodes a static WebP image into top-down 32bpp BGRA after validating limits.
bool decode_webp_to_bgra(
    std::span<const std::uint8_t> encoded_bytes,
    const clip_poc::ImageLimits& limits,
    clip_poc::DecodedImage& out_image,
    std::string& out_error);

}  // namespace clipqs::clipboard
