#pragma once

#include "protocol/protocol_types.hpp"
#include "security/crypto_win.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace clipqs::security {

inline std::int64_t now_unix_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

struct ServerIdentity {
    std::string server_id;
    std::string server_name;
    std::string server_host;
    std::string cert_pem;
    std::string key_pem;
    std::string cert_sha256_hex;
    std::string spki_sha256_base64;
};

struct TrustedDevice {
    std::string device_id;
    std::string device_name;
    std::string device_secret_base64url;
    std::int64_t paired_at_ms = 0;
    std::int64_t last_seen_at_ms = 0;
};

struct AppSettings {
    bool start_with_windows = false;
    bool minimize_to_tray = true;
    bool require_receive_confirmation = false;
    bool enable_global_hotkey = true;
    std::uint32_t hotkey_modifiers = 0x0002U | 0x0001U;  // MOD_CONTROL | MOD_ALT
    std::uint32_t hotkey_vk = '8';
    std::uint16_t configured_port = clipqs::protocol::kDefaultPort;
    bool auto_port_fallback = true;
    bool auto_check_updates = true;
    std::int64_t last_update_check_ms = 0;
};

struct ActivePairingSession {
    std::string pairing_token;
    std::int64_t created_at_ms = 0;
    std::int64_t expires_at_ms = 0;
    bool active = false;
    bool used = false;
    int failed_attempts = 0;
    std::uint64_t generation = 0;
};

struct PairingCompleteRequest {
    int protocol_version = 0;
    std::string pairing_token;
    std::string client_device_id;
    std::string client_name;
};

struct PairingCompleteResponse {
    bool ok = false;
    int http_status = 400;
    std::string error_code;
    std::string error_message;
    std::string server_id;
    std::string server_name;
    std::string server_host;
    std::string device_secret_base64url;
};

using PairingApprovalCallback = std::function<bool(
    std::string_view client_device_id,
    std::string_view client_name)>;

class TrustStore {
public:
    explicit TrustStore(std::filesystem::path data_dir = {});
    ~TrustStore();

    TrustStore(const TrustStore&) = delete;
    TrustStore& operator=(const TrustStore&) = delete;

    static std::filesystem::path default_data_dir();
    const std::filesystem::path& data_dir() const { return data_dir_; }

    // Loads DPAPI-protected ServerIdentity or creates + persists a new EC P-256 identity.
    bool load_or_create_identity(
        std::string_view default_server_name,
        ServerIdentity& out_identity,
        std::string& out_error);

    std::optional<ServerIdentity> get_identity() const;
    bool update_server_name(std::string_view new_server_name, std::string& out_error);

    // Trusted device management (DPAPI CurrentUser encrypted at rest).
    bool load_devices(std::string& out_error);
    std::vector<TrustedDevice> list_devices() const;
    std::optional<TrustedDevice> find_device(std::string_view device_id) const;
    bool upsert_device(const TrustedDevice& device, std::string& out_error);
    bool touch_device_last_seen(std::string_view device_id, std::int64_t ts_ms);
    bool revoke_device(std::string_view device_id, std::string& out_error);
    bool revoke_all_devices(std::string& out_error);

    // App settings (non-secret preferences).
    AppSettings load_settings() const;
    bool save_settings(const AppSettings& settings, std::string& out_error) const;

    // Single-use 300s (5 min) pairing session management.
    ActivePairingSession begin_pairing(std::uint64_t ttl_seconds = clipqs::protocol::ProtocolLimits{}.pairing_ttl_seconds);
    void cancel_pairing();
    std::optional<ActivePairingSession> current_pairing_snapshot() const;

    // Validates pairing token in constant time, burns single-use token atomically,
    // invokes user confirmation callback if provided, and persists a fresh 256-bit deviceSecret.
    PairingCompleteResponse complete_pairing(
        const PairingCompleteRequest& req,
        const PairingApprovalCallback& approval_cb = nullptr);

private:
    bool save_identity_locked(const ServerIdentity& id, std::string& out_error) const;
    bool save_devices_locked(std::string& out_error) const;

    std::filesystem::path data_dir_;
    mutable std::mutex mutex_;
    std::optional<ServerIdentity> identity_;
    std::vector<TrustedDevice> devices_;
    ActivePairingSession pairing_;
    std::uint64_t pairing_generation_seq_ = 0;
};

// Scoped short-lived token registry for HTTPS binary upload/download routes (C20).
enum class HttpRouteMethod { Put, Get };

struct TransferItemAuthSpec {
    std::string item_id;
    std::uint64_t expected_size_bytes = 0;
    std::string expected_sha256;
    std::string mime_type;
    bool in_flight = false;
    bool completed = false;
};

struct AuthorizedTransferGrant {
    std::string transfer_id;
    std::string session_id;
    std::string device_id;
    clipqs::protocol::Direction direction = clipqs::protocol::Direction::AndroidToWindows;
    std::string transfer_token;
    std::int64_t expires_at_ms = 0;
    bool cancelled = false;
    std::unordered_map<std::string, TransferItemAuthSpec> items;
};

struct RouteAuthCheckResult {
    bool ok = false;
    int http_status = 403;
    std::string error_code;
    std::string error_message;
    std::uint64_t expected_size_bytes = 0;
    std::string expected_sha256;
    std::string mime_type;
    clipqs::protocol::Direction direction = clipqs::protocol::Direction::AndroidToWindows;
};

class TransferAuthRegistry {
public:
    void register_transfer(
        const std::string& transfer_id,
        const std::string& session_id,
        const std::string& device_id,
        clipqs::protocol::Direction direction,
        const std::string& transfer_token,
        std::int64_t expires_at_ms,
        const std::vector<clipqs::protocol::ClipboardItemMeta>& items);

    RouteAuthCheckResult begin_item_request(
        HttpRouteMethod method,
        std::string_view transfer_id,
        std::string_view item_id,
        std::string_view device_id,
        std::string_view bearer_token,
        const TrustStore& trust_store);

    void finish_item_request(
        std::string_view transfer_id,
        std::string_view item_id,
        bool succeeded);

    bool authorize_delete(
        std::string_view transfer_id,
        std::string_view device_id,
        std::string_view bearer_token,
        const TrustStore& trust_store,
        std::string& out_error_code,
        std::string& out_error_message) const;

    bool is_transfer_active_for_io(
        std::string_view transfer_id,
        std::string_view device_id,
        std::string_view session_id,
        const TrustStore& trust_store) const;

    void cancel_transfer(std::string_view transfer_id);
    void revoke_device_grants(std::string_view device_id);
    void revoke_session_grants(std::string_view session_id);
    void remove_transfer(std::string_view transfer_id);
    void purge_expired(std::int64_t now_ms = now_unix_ms());

private:
    mutable std::mutex mutex_;
    std::unordered_map<std::string, AuthorizedTransferGrant> grants_;
};

// Atomic temp-file write helper (public for other Windows modules).
bool atomic_write_file(
    const std::filesystem::path& path,
    std::span<const std::uint8_t> bytes,
    std::string& out_error);

}  // namespace clipqs::security
