#include "clipboard/webp_codec.hpp"

#include <webp/decode.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <limits>
#include <vector>

namespace clipqs::clipboard {

bool looks_like_webp(std::span<const std::uint8_t> bytes) {
    if (bytes.size() < 12) {
        return false;
    }
    return std::memcmp(bytes.data(), "RIFF", 4) == 0 &&
           std::memcmp(bytes.data() + 8, "WEBP", 4) == 0;
}

bool validate_webp_metadata(
    std::span<const std::uint8_t> encoded_bytes,
    const clip_poc::ImageLimits& limits,
    std::uint32_t& out_width,
    std::uint32_t& out_height,
    bool& out_is_animated,
    std::string& out_error) {
    out_width = 0;
    out_height = 0;
    out_is_animated = false;

    if (encoded_bytes.empty()) {
        out_error = "Empty WebP payload";
        return false;
    }
    if (encoded_bytes.size() > limits.max_encoded_bytes) {
        out_error = "WebP payload exceeds encoded size limit";
        return false;
    }
    if (!looks_like_webp(encoded_bytes)) {
        out_error = "Not a WebP RIFF/WEBP header";
        return false;
    }

    WebPBitstreamFeatures features = {};
    const VP8StatusCode status = WebPGetFeatures(encoded_bytes.data(), encoded_bytes.size(), &features);
    if (status != VP8_STATUS_OK) {
        out_error = "Invalid WebP bitstream header (status=" + std::to_string(static_cast<int>(status)) + ")";
        return false;
    }

    if (features.has_animation != 0) {
        out_is_animated = true;
        out_error = "Animated WebP is not supported; send a static image";
        return false;
    }

    if (features.width <= 0 || features.height <= 0) {
        out_error = "Invalid WebP dimensions";
        return false;
    }

    out_width = static_cast<std::uint32_t>(features.width);
    out_height = static_cast<std::uint32_t>(features.height);

    if (out_width > limits.max_width || out_height > limits.max_height) {
        out_error = "WebP dimensions exceed max_width/max_height";
        return false;
    }
    const std::uint64_t pixels = static_cast<std::uint64_t>(out_width) * static_cast<std::uint64_t>(out_height);
    if (pixels > limits.max_pixels) {
        out_error = "WebP pixel count exceeds max_pixels limit";
        return false;
    }
    return true;
}

bool validate_webp_file_metadata(
    const std::filesystem::path& file_path,
    const clip_poc::ImageLimits& limits,
    std::uint32_t& out_width,
    std::uint32_t& out_height,
    bool& out_is_animated,
    std::string& out_error) {
    out_width = 0;
    out_height = 0;
    out_is_animated = false;

    std::error_code ec;
    const std::uint64_t file_sz = std::filesystem::file_size(file_path, ec);
    if (ec || file_sz == 0) {
        out_error = "Empty or missing WebP payload";
        return false;
    }
    if (file_sz > limits.max_encoded_bytes) {
        out_error = "WebP payload exceeds encoded size limit";
        return false;
    }

    constexpr std::uint64_t kMaxHeaderRead = 262144ULL;
    const std::size_t to_read = static_cast<std::size_t>((std::min)(file_sz, kMaxHeaderRead));
    std::vector<std::uint8_t> header(to_read);
    std::ifstream ifs(file_path, std::ios::binary);
    if (!ifs.is_open() ||
        !ifs.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(to_read))) {
        out_error = "Failed to read WebP file header";
        return false;
    }
    return validate_webp_metadata(header, limits, out_width, out_height, out_is_animated, out_error);
}

bool decode_webp_to_bgra(
    std::span<const std::uint8_t> encoded_bytes,
    const clip_poc::ImageLimits& limits,
    clip_poc::DecodedImage& out_image,
    std::string& out_error) {
    std::uint32_t w = 0;
    std::uint32_t h = 0;
    bool animated = false;
    if (!validate_webp_metadata(encoded_bytes, limits, w, h, animated, out_error)) {
        return false;
    }

    const std::uint64_t stride64 = static_cast<std::uint64_t>(w) * 4ULL;
    const std::uint64_t total_bytes64 = stride64 * static_cast<std::uint64_t>(h);
    if (stride64 > static_cast<std::uint64_t>((std::numeric_limits<int>::max)()) ||
        total_bytes64 > static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)())) {
        out_error = "Decoded WebP buffer size overflow";
        return false;
    }

    out_image.width = w;
    out_image.height = h;
    out_image.bgra_pixels.assign(static_cast<std::size_t>(total_bytes64), 0);

    std::uint8_t* decoded = WebPDecodeBGRAInto(
        encoded_bytes.data(),
        encoded_bytes.size(),
        out_image.bgra_pixels.data(),
        out_image.bgra_pixels.size(),
        static_cast<int>(stride64));
    if (decoded == nullptr) {
        out_image.bgra_pixels.clear();
        out_error = "WebPDecodeBGRAInto failed";
        return false;
    }
    return true;
}

}  // namespace clipqs::clipboard
