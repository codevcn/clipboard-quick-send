#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace clipqs::security {

std::vector<std::uint8_t> random_bytes(std::size_t count);
std::string generate_uuid_v4();
std::string generate_random_token_base64url(std::size_t byte_count = 32);

bool constant_time_equal(std::span<const std::uint8_t> a, std::span<const std::uint8_t> b);
bool constant_time_equal_str(std::string_view a, std::string_view b);

std::string base64_encode(std::span<const std::uint8_t> data);
std::string base64url_encode(std::span<const std::uint8_t> data);
bool base64url_decode(std::string_view encoded, std::vector<std::uint8_t>& out);

std::string sha256_hex(std::span<const std::uint8_t> data);
std::vector<std::uint8_t> hmac_sha256(
    std::span<const std::uint8_t> key,
    std::span<const std::uint8_t> message);

class IncrementalSha256 {
public:
    IncrementalSha256();
    ~IncrementalSha256();

    IncrementalSha256(const IncrementalSha256&) = delete;
    IncrementalSha256& operator=(const IncrementalSha256&) = delete;

    void update(std::span<const std::uint8_t> chunk);
    std::string finish_hex();

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

struct GeneratedTlsIdentity {
    std::string cert_pem;
    std::string key_pem;
    std::string cert_sha256_hex;
    std::string spki_sha256_base64;
};

// Generates ECDSA P-256 self-signed X.509 certificate with SAN=DNS:<server_host>.
bool generate_self_signed_ec_p256_cert(
    std::string_view server_host,
    std::string_view common_name,
    GeneratedTlsIdentity& out,
    std::string& out_error);

// Computes cert_sha256_hex and spki_sha256_base64 from an existing PEM cert.
bool compute_cert_fingerprints(
    std::string_view cert_pem,
    std::string& out_cert_sha256_hex,
    std::string& out_spki_sha256_base64,
    std::string& out_error);

// Windows DPAPI CurrentUser encryption/decryption (no CRYPTPROTECT_LOCAL_MACHINE).
bool dpapi_protect(
    std::span<const std::uint8_t> plaintext,
    std::vector<std::uint8_t>& out_ciphertext,
    std::string& out_error);

bool dpapi_unprotect(
    std::span<const std::uint8_t> ciphertext,
    std::vector<std::uint8_t>& out_plaintext,
    std::string& out_error);

}  // namespace clipqs::security
