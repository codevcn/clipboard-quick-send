#include "security/crypto_win.hpp"

#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <openssl/asn1.h>
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>

namespace clipqs::security {
namespace {

struct AlgGuard {
    BCRYPT_ALG_HANDLE h = nullptr;
    ~AlgGuard() {
        if (h != nullptr) BCryptCloseAlgorithmProvider(h, 0);
    }
};

struct HashGuard {
    BCRYPT_HASH_HANDLE h = nullptr;
    ~HashGuard() {
        if (h != nullptr) BCryptDestroyHash(h);
    }
};

template <typename T, void (*Fn)(T*)>
struct OsslDeleter {
    void operator()(T* p) const noexcept {
        if (p != nullptr) Fn(p);
    }
};

template <typename T, void (*Fn)(T*)>
using OsslPtr = std::unique_ptr<T, OsslDeleter<T, Fn>>;

void bio_free_all_wrap(BIO* b) { BIO_free_all(b); }

std::string to_lower_hex(std::span<const std::uint8_t> bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (std::uint8_t b : bytes) {
        out.push_back(kHex[(b >> 4) & 0x0F]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

bool add_x509_ext(X509* cert, int nid, const char* value) {
    X509V3_CTX ctx{};
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, cert, cert, nullptr, nullptr, 0);
    OsslPtr<X509_EXTENSION, X509_EXTENSION_free> ext(
        X509V3_EXT_conf_nid(nullptr, &ctx, nid, value));
    if (!ext) return false;
    return X509_add_ext(cert, ext.get(), -1) == 1;
}

}  // namespace

std::vector<std::uint8_t> random_bytes(std::size_t count) {
    std::vector<std::uint8_t> out(count);
    if (count == 0) return out;
    NTSTATUS st = BCryptGenRandom(
        nullptr,
        out.data(),
        static_cast<ULONG>(out.size()),
        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (st < 0) {
        throw std::runtime_error("BCryptGenRandom failed");
    }
    return out;
}

std::string generate_uuid_v4() {
    auto b = random_bytes(16);
    b[6] = static_cast<std::uint8_t>((b[6] & 0x0F) | 0x40);
    b[8] = static_cast<std::uint8_t>((b[8] & 0x3F) | 0x80);
    char buf[37]{};
    std::snprintf(
        buf, sizeof(buf),
        "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
        b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
    return std::string(buf);
}

std::string generate_random_token_base64url(std::size_t byte_count) {
    return base64url_encode(random_bytes(byte_count));
}

bool constant_time_equal(std::span<const std::uint8_t> a, std::span<const std::uint8_t> b) {
    if (a.size() != b.size()) return false;
    volatile std::uint8_t diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<std::uint8_t>(a[i] ^ b[i]);
    }
    return diff == 0;
}

bool constant_time_equal_str(std::string_view a, std::string_view b) {
    return constant_time_equal(
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(a.data()), a.size()),
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(b.data()), b.size()));
}

std::string base64_encode(std::span<const std::uint8_t> data) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    for (std::size_t i = 0; i < data.size(); i += 3) {
        const std::uint32_t b0 = data[i];
        const bool has1 = (i + 1) < data.size();
        const bool has2 = (i + 2) < data.size();
        const std::uint32_t b1 = has1 ? data[i + 1] : 0;
        const std::uint32_t b2 = has2 ? data[i + 2] : 0;
        const std::uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kAlphabet[(triple >> 18) & 0x3F]);
        out.push_back(kAlphabet[(triple >> 12) & 0x3F]);
        out.push_back(has1 ? kAlphabet[(triple >> 6) & 0x3F] : '=');
        out.push_back(has2 ? kAlphabet[triple & 0x3F] : '=');
    }
    return out;
}

std::string base64url_encode(std::span<const std::uint8_t> data) {
    std::string b64 = base64_encode(data);
    for (char& c : b64) {
        if (c == '+') c = '-';
        else if (c == '/') c = '_';
    }
    while (!b64.empty() && b64.back() == '=') {
        b64.pop_back();
    }
    return b64;
}

bool base64url_decode(std::string_view encoded, std::vector<std::uint8_t>& out) {
    out.clear();
    if (encoded.empty()) return true;
    auto val = [](unsigned char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '-' || c == '+') return 62;
        if (c == '_' || c == '/') return 63;
        return -1;
    };
    while (!encoded.empty() && encoded.back() == '=') {
        encoded.remove_suffix(1);
    }
    if (encoded.size() % 4 == 1) return false;
    out.reserve((encoded.size() * 3) / 4);
    std::uint32_t accum = 0;
    int bits = 0;
    for (unsigned char c : encoded) {
        const int v = val(c);
        if (v < 0) {
            out.clear();
            return false;
        }
        accum = (accum << 6) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::uint8_t>((accum >> bits) & 0xFFu));
        }
    }
    return true;
}

struct IncrementalSha256::Impl {
    AlgGuard alg;
    HashGuard hash;
    std::vector<UCHAR> obj;
    bool finished = false;
};

IncrementalSha256::IncrementalSha256() : impl_(new Impl()) {
    NTSTATUS st = BCryptOpenAlgorithmProvider(&impl_->alg.h, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    if (st < 0) throw std::runtime_error("BCryptOpenAlgorithmProvider failed");
    DWORD obj_len = 0;
    DWORD cb = 0;
    st = BCryptGetProperty(
        impl_->alg.h, BCRYPT_OBJECT_LENGTH,
        reinterpret_cast<PUCHAR>(&obj_len), sizeof(obj_len), &cb, 0);
    if (st < 0 || obj_len == 0) throw std::runtime_error("BCryptGetProperty failed");
    impl_->obj.resize(obj_len);
    st = BCryptCreateHash(impl_->alg.h, &impl_->hash.h, impl_->obj.data(), obj_len, nullptr, 0, 0);
    if (st < 0) throw std::runtime_error("BCryptCreateHash failed");
}

IncrementalSha256::~IncrementalSha256() {
    delete impl_;
}

void IncrementalSha256::update(std::span<const std::uint8_t> chunk) {
    if (impl_->finished) throw std::runtime_error("IncrementalSha256 already finished");
    if (chunk.empty()) return;
    NTSTATUS st = BCryptHashData(
        impl_->hash.h,
        const_cast<PUCHAR>(chunk.data()),
        static_cast<ULONG>(chunk.size()),
        0);
    if (st < 0) throw std::runtime_error("BCryptHashData failed");
}

std::string IncrementalSha256::finish_hex() {
    if (impl_->finished) throw std::runtime_error("IncrementalSha256 already finished");
    impl_->finished = true;
    std::array<std::uint8_t, 32> digest{};
    NTSTATUS st = BCryptFinishHash(impl_->hash.h, digest.data(), static_cast<ULONG>(digest.size()), 0);
    if (st < 0) throw std::runtime_error("BCryptFinishHash failed");
    return to_lower_hex(digest);
}

std::string sha256_hex(std::span<const std::uint8_t> data) {
    IncrementalSha256 hasher;
    hasher.update(data);
    return hasher.finish_hex();
}

std::vector<std::uint8_t> hmac_sha256(
    std::span<const std::uint8_t> key,
    std::span<const std::uint8_t> message) {
    AlgGuard alg;
    NTSTATUS st = BCryptOpenAlgorithmProvider(
        &alg.h, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG);
    if (st < 0) throw std::runtime_error("BCryptOpenAlgorithmProvider(HMAC) failed");

    DWORD obj_len = 0;
    DWORD cb = 0;
    st = BCryptGetProperty(
        alg.h, BCRYPT_OBJECT_LENGTH,
        reinterpret_cast<PUCHAR>(&obj_len), sizeof(obj_len), &cb, 0);
    if (st < 0 || obj_len == 0) throw std::runtime_error("BCryptGetProperty(HMAC) failed");

    std::vector<UCHAR> obj(obj_len);
    HashGuard hash;
    st = BCryptCreateHash(
        alg.h, &hash.h, obj.data(), obj_len,
        const_cast<PUCHAR>(key.data()), static_cast<ULONG>(key.size()), 0);
    if (st < 0) throw std::runtime_error("BCryptCreateHash(HMAC) failed");

    if (!message.empty()) {
        st = BCryptHashData(
            hash.h,
            const_cast<PUCHAR>(message.data()),
            static_cast<ULONG>(message.size()),
            0);
        if (st < 0) throw std::runtime_error("BCryptHashData(HMAC) failed");
    }

    std::vector<std::uint8_t> digest(32);
    st = BCryptFinishHash(hash.h, digest.data(), static_cast<ULONG>(digest.size()), 0);
    if (st < 0) throw std::runtime_error("BCryptFinishHash(HMAC) failed");
    return digest;
}

bool compute_cert_fingerprints(
    std::string_view cert_pem,
    std::string& out_cert_sha256_hex,
    std::string& out_spki_sha256_base64,
    std::string& out_error) {
    OsslPtr<BIO, bio_free_all_wrap> bio(BIO_new_mem_buf(cert_pem.data(), static_cast<int>(cert_pem.size())));
    if (!bio) {
        out_error = "BIO_new_mem_buf failed";
        return false;
    }
    OsslPtr<X509, X509_free> cert(PEM_read_bio_X509(bio.get(), nullptr, nullptr, nullptr));
    if (!cert) {
        out_error = "PEM_read_bio_X509 failed";
        return false;
    }

    std::array<unsigned char, EVP_MAX_MD_SIZE> md{};
    unsigned int md_len = 0;
    if (X509_digest(cert.get(), EVP_sha256(), md.data(), &md_len) != 1 || md_len != 32) {
        out_error = "X509_digest failed";
        return false;
    }
    out_cert_sha256_hex = to_lower_hex(std::span<const std::uint8_t>(md.data(), md_len));

    X509_PUBKEY* pubkey = X509_get_X509_PUBKEY(cert.get());
    if (pubkey == nullptr) {
        out_error = "X509_get_X509_PUBKEY failed";
        return false;
    }
    unsigned char* der = nullptr;
    const int der_len = i2d_X509_PUBKEY(pubkey, &der);
    if (der_len <= 0 || der == nullptr) {
        out_error = "i2d_X509_PUBKEY failed";
        return false;
    }
    std::array<unsigned char, 32> spki_digest{};
    unsigned int spki_len = 0;
    const int evp_ok = EVP_Digest(der, static_cast<std::size_t>(der_len), spki_digest.data(), &spki_len, EVP_sha256(), nullptr);
    OPENSSL_free(der);
    if (evp_ok != 1 || spki_len != 32) {
        out_error = "EVP_Digest(SPKI) failed";
        return false;
    }
    out_spki_sha256_base64 = base64_encode(spki_digest);
    return true;
}

bool generate_self_signed_ec_p256_cert(
    std::string_view server_host,
    std::string_view common_name,
    GeneratedTlsIdentity& out,
    std::string& out_error) {
    OsslPtr<EVP_PKEY, EVP_PKEY_free> pkey(EVP_EC_gen("P-256"));
    if (!pkey) {
        out_error = "EVP_EC_gen(P-256) failed";
        return false;
    }

    OsslPtr<X509, X509_free> x509(X509_new());
    if (!x509) {
        out_error = "X509_new failed";
        return false;
    }

    X509_set_version(x509.get(), 2);  // v3

    auto serial_bytes = random_bytes(16);
    serial_bytes[0] &= 0x7F;
    if (serial_bytes[0] == 0) serial_bytes[0] = 1;
    OsslPtr<BIGNUM, BN_free> bn(BN_bin2bn(serial_bytes.data(), static_cast<int>(serial_bytes.size()), nullptr));
    if (!bn || !BN_to_ASN1_INTEGER(bn.get(), X509_get_serialNumber(x509.get()))) {
        out_error = "Failed to set X509 serial";
        return false;
    }

    X509_gmtime_adj(X509_getm_notBefore(x509.get()), -3600);
    X509_gmtime_adj(X509_getm_notAfter(x509.get()), 60L * 60L * 24L * 3650L);

    if (X509_set_pubkey(x509.get(), pkey.get()) != 1) {
        out_error = "X509_set_pubkey failed";
        return false;
    }

    X509_NAME* name = X509_get_subject_name(x509.get());
    std::string cn(common_name);
    X509_NAME_add_entry_by_txt(
        name, "CN", MBSTRING_UTF8,
        reinterpret_cast<const unsigned char*>(cn.c_str()), static_cast<int>(cn.size()), -1, 0);
    X509_set_issuer_name(x509.get(), name);

    const std::string san_val = "DNS:" + std::string(server_host);
    if (!add_x509_ext(x509.get(), NID_basic_constraints, "critical,CA:FALSE") ||
        !add_x509_ext(x509.get(), NID_key_usage, "critical,digitalSignature,keyEncipherment") ||
        !add_x509_ext(x509.get(), NID_ext_key_usage, "serverAuth") ||
        !add_x509_ext(x509.get(), NID_subject_key_identifier, "hash") ||
        !add_x509_ext(x509.get(), NID_subject_alt_name, san_val.c_str())) {
        out_error = "Failed to add X.509 v3 extensions";
        return false;
    }

    if (X509_sign(x509.get(), pkey.get(), EVP_sha256()) <= 0) {
        out_error = "X509_sign failed";
        return false;
    }

    OsslPtr<BIO, bio_free_all_wrap> cert_bio(BIO_new(BIO_s_mem()));
    OsslPtr<BIO, bio_free_all_wrap> key_bio(BIO_new(BIO_s_mem()));
    if (!cert_bio || !key_bio ||
        PEM_write_bio_X509(cert_bio.get(), x509.get()) != 1 ||
        PEM_write_bio_PrivateKey(key_bio.get(), pkey.get(), nullptr, nullptr, 0, nullptr, nullptr) != 1) {
        out_error = "PEM_write_bio failed";
        return false;
    }

    BUF_MEM* cert_mem = nullptr;
    BUF_MEM* key_mem = nullptr;
    BIO_get_mem_ptr(cert_bio.get(), &cert_mem);
    BIO_get_mem_ptr(key_bio.get(), &key_mem);
    out.cert_pem.assign(cert_mem->data, cert_mem->length);
    out.key_pem.assign(key_mem->data, key_mem->length);

    return compute_cert_fingerprints(out.cert_pem, out.cert_sha256_hex, out.spki_sha256_base64, out_error);
}

bool dpapi_protect(
    std::span<const std::uint8_t> plaintext,
    std::vector<std::uint8_t>& out_ciphertext,
    std::string& out_error) {
    DATA_BLOB in{};
    in.cbData = static_cast<DWORD>(plaintext.size());
    in.pbData = const_cast<BYTE*>(plaintext.data());

    DATA_BLOB out{};
    // CurrentUser scope only (do NOT pass CRYPTPROTECT_LOCAL_MACHINE).
    if (!CryptProtectData(&in, L"ClipboardQuickSend", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        out_error = "CryptProtectData failed (err=" + std::to_string(GetLastError()) + ")";
        return false;
    }
    out_ciphertext.assign(out.pbData, out.pbData + out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return true;
}

bool dpapi_unprotect(
    std::span<const std::uint8_t> ciphertext,
    std::vector<std::uint8_t>& out_plaintext,
    std::string& out_error) {
    if (ciphertext.empty()) {
        out_error = "Empty DPAPI ciphertext";
        return false;
    }
    DATA_BLOB in{};
    in.cbData = static_cast<DWORD>(ciphertext.size());
    in.pbData = const_cast<BYTE*>(ciphertext.data());

    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        out_error = "CryptUnprotectData failed (err=" + std::to_string(GetLastError()) + ")";
        return false;
    }
    out_plaintext.assign(out.pbData, out.pbData + out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return true;
}

}  // namespace clipqs::security
