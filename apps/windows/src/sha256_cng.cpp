#include "sha256_cng.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <array>
#include <cstdio>
#include <stdexcept>
#include <vector>

namespace clip_poc {
namespace {

struct AlgHandle {
    BCRYPT_ALG_HANDLE handle = nullptr;
    ~AlgHandle() {
        if (handle != nullptr) {
            BCryptCloseAlgorithmProvider(handle, 0);
        }
    }
};

struct HashHandle {
    BCRYPT_HASH_HANDLE handle = nullptr;
    ~HashHandle() {
        if (handle != nullptr) {
            BCryptDestroyHash(handle);
        }
    }
};

}  // namespace

std::string compute_sha256_hex(std::span<const std::uint8_t> data) {
    AlgHandle alg;
    NTSTATUS status = BCryptOpenAlgorithmProvider(
        &alg.handle, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    if (status < 0) {
        throw std::runtime_error("BCryptOpenAlgorithmProvider(SHA256) failed");
    }

    DWORD obj_len = 0;
    DWORD result_len = 0;
    status = BCryptGetProperty(
        alg.handle, BCRYPT_OBJECT_LENGTH,
        reinterpret_cast<PUCHAR>(&obj_len), sizeof(obj_len), &result_len, 0);
    if (status < 0 || obj_len == 0) {
        throw std::runtime_error("BCryptGetProperty(BCRYPT_OBJECT_LENGTH) failed");
    }

    DWORD hash_len = 0;
    status = BCryptGetProperty(
        alg.handle, BCRYPT_HASH_LENGTH,
        reinterpret_cast<PUCHAR>(&hash_len), sizeof(hash_len), &result_len, 0);
    if (status < 0 || hash_len != 32) {
        throw std::runtime_error("BCryptGetProperty(BCRYPT_HASH_LENGTH) failed");
    }

    std::vector<UCHAR> hash_obj(obj_len);
    HashHandle hash;
    status = BCryptCreateHash(
        alg.handle, &hash.handle, hash_obj.data(), obj_len, nullptr, 0, 0);
    if (status < 0) {
        throw std::runtime_error("BCryptCreateHash failed");
    }

    if (!data.empty()) {
        // BCryptHashData takes non-const PUCHAR but does not modify the buffer.
        status = BCryptHashData(
            hash.handle, const_cast<PUCHAR>(data.data()),
            static_cast<ULONG>(data.size()), 0);
        if (status < 0) {
            throw std::runtime_error("BCryptHashData failed");
        }
    }

    std::array<std::uint8_t, 32> digest{};
    status = BCryptFinishHash(
        hash.handle, digest.data(), static_cast<ULONG>(digest.size()), 0);
    if (status < 0) {
        throw std::runtime_error("BCryptFinishHash failed");
    }

    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(64);
    for (std::uint8_t byte : digest) {
        hex.push_back(kHex[(byte >> 4) & 0x0F]);
        hex.push_back(kHex[byte & 0x0F]);
    }
    return hex;
}

}  // namespace clip_poc
