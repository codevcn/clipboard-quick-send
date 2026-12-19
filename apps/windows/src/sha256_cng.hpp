#pragma once

#include <cstdint>
#include <span>
#include <string>

namespace clip_poc {

// Computes lowercase hex SHA-256 digest using Windows CNG (bcrypt.dll).
// Throws std::runtime_error on Windows CNG failure.
std::string compute_sha256_hex(std::span<const std::uint8_t> data);

}  // namespace clip_poc
