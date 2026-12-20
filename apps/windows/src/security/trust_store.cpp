#include "security/trust_store.hpp"

#include "protocol/protocol_codec.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shlobj.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>

namespace clipqs::security {
namespace {

constexpr int kMaxPairingFailedAttempts = 5;

std::string default_computer_name_utf8() {
    wchar_t buf[MAX_COMPUTERNAME_LENGTH + 1] = {};
    DWORD len = MAX_COMPUTERNAME_LENGTH + 1;
    if (!GetComputerNameW(buf, &len) || len == 0) {
        return "Windows-PC";
    }
    int needed = WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(len), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return "Windows-PC";
    }
    std::string utf8(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(len), utf8.data(), needed, nullptr, nullptr);
    return utf8;
}

std::string sanitize_host_label(std::string_view server_id) {
    std::string short_id;
    short_id.reserve(8);
    for (char c : server_id) {
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) {
            short_id.push_back(c);
        } else if (c >= 'A' && c <= 'F') {
            short_id.push_back(static_cast<char>(c - 'A' + 'a'));
        }
        if (short_id.size() == 8) {
            break;
        }
    }
    if (short_id.empty()) {
        short_id = "00000000";
    }
    return "clipqs-" + short_id + ".local";
}

void secure_wipe_string(std::string& s) {
    if (!s.empty()) {
        SecureZeroMemory(s.data(), s.size());
        s.clear();
    }
}

bool read_file_bytes(const std::filesystem::path& path, std::vector<std::uint8_t>& out, std::string& out_error) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        out_error = "Failed to open file";
        return false;
    }
    const std::streamsize size = ifs.tellg();
    if (size < 0 || size > 64 * 1024 * 1024) {
        out_error = "File size out of range";
        return false;
    }
    ifs.seekg(0, std::ios::beg);
    out.resize(static_cast<std::size_t>(size));
    if (size > 0 && !ifs.read(reinterpret_cast<char*>(out.data()), size)) {
        out_error = "Failed to read file bytes";
        return false;
    }
    return true;
}

bool write_dpapi_json(
    const std::filesystem::path& path,
    const nlohmann::json& j,
    std::string& out_error) {
    std::string dumped = j.dump();
    std::vector<std::uint8_t> cipher;
    const bool ok = dpapi_protect(
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(dumped.data()), dumped.size()),
        cipher,
        out_error);
    secure_wipe_string(dumped);
    if (!ok) {
        return false;
    }
    return atomic_write_file(path, cipher, out_error);
}

bool read_dpapi_json(
    const std::filesystem::path& path,
    nlohmann::json& out_json,
    std::string& out_error) {
    std::vector<std::uint8_t> cipher;
    if (!read_file_bytes(path, cipher, out_error)) {
        return false;
    }
    std::vector<std::uint8_t> plain;
    if (!dpapi_unprotect(cipher, plain, out_error)) {
        return false;
    }
    try {
        std::string_view sv(reinterpret_cast<const char*>(plain.data()), plain.size());
        out_json = nlohmann::json::parse(sv);
        if (!plain.empty()) {
            SecureZeroMemory(plain.data(), plain.size());
        }
        return true;
    } catch (const std::exception& e) {
        if (!plain.empty()) {
            SecureZeroMemory(plain.data(), plain.size());
        }
        out_error = std::string("DPAPI JSON parse error: ") + e.what();
        return false;
    }
}

}  // namespace

bool atomic_write_file(
    const std::filesystem::path& path,
    std::span<const std::uint8_t> bytes,
    std::string& out_error) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            out_error = "Failed to create directory: " + ec.message();
            return false;
        }
    }

    const std::filesystem::path tmp_path =
        path.parent_path() / (path.filename().wstring() + L".tmp");
    {
        std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            out_error = "Failed to open temporary file for atomic write";
            return false;
        }
        if (!bytes.empty()) {
            ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        }
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            std::filesystem::remove(tmp_path, ec);
            out_error = "Failed flushing temporary file";
            return false;
        }
    }

    if (!MoveFileExW(
            tmp_path.c_str(),
            path.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD err = GetLastError();
        std::filesystem::remove(tmp_path, ec);
        out_error = "MoveFileExW failed: error " + std::to_string(err);
        return false;
    }
    return true;
}

std::filesystem::path TrustStore::default_data_dir() {
    wchar_t* local_app_data = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app_data)) &&
        local_app_data != nullptr) {
        std::filesystem::path dir(local_app_data);
        CoTaskMemFree(local_app_data);
        return dir / L"ClipboardQuickSend";
    }
    return std::filesystem::current_path() / L".clipqs-data";
}

TrustStore::TrustStore(std::filesystem::path data_dir)
    : data_dir_(data_dir.empty() ? default_data_dir() : std::move(data_dir)) {}

TrustStore::~TrustStore() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (identity_.has_value()) {
        secure_wipe_string(identity_->key_pem);
    }
    for (auto& d : devices_) {
        secure_wipe_string(d.device_secret_base64url);
    }
    secure_wipe_string(pairing_.pairing_token);
}

bool TrustStore::load_or_create_identity(
    std::string_view default_server_name,
    ServerIdentity& out_identity,
    std::string& out_error) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto id_path = data_dir_ / "server_identity.dpapi.bin";

    if (std::filesystem::exists(id_path)) {
        nlohmann::json j;
        if (read_dpapi_json(id_path, j, out_error) && j.is_object()) {
            ServerIdentity loaded;
            loaded.server_id = j.value("serverId", "");
            loaded.server_name = j.value("serverName", "");
            loaded.server_host = j.value("serverHost", "");
            loaded.cert_pem = j.value("certPem", "");
            loaded.key_pem = j.value("keyPem", "");
            if (!loaded.server_id.empty() && !loaded.cert_pem.empty() && !loaded.key_pem.empty()) {
                if (loaded.server_host.empty()) {
                    loaded.server_host = sanitize_host_label(loaded.server_id);
                }
                if (compute_cert_fingerprints(
                        loaded.cert_pem,
                        loaded.cert_sha256_hex,
                        loaded.spki_sha256_base64,
                        out_error)) {
                    identity_ = loaded;
                    out_identity = loaded;
                    return true;
                }
            }
        }
        return false;
    }

    ServerIdentity created;
    created.server_id = generate_uuid_v4();
    created.server_name = default_server_name.empty()
                              ? default_computer_name_utf8()
                              : std::string(default_server_name);
    created.server_host = sanitize_host_label(created.server_id);

    GeneratedTlsIdentity tls_id;
    if (!generate_self_signed_ec_p256_cert(
            created.server_host,
            created.server_name,
            tls_id,
            out_error)) {
        return false;
    }
    created.cert_pem = std::move(tls_id.cert_pem);
    created.key_pem = std::move(tls_id.key_pem);
    created.cert_sha256_hex = std::move(tls_id.cert_sha256_hex);
    created.spki_sha256_base64 = std::move(tls_id.spki_sha256_base64);

    if (!save_identity_locked(created, out_error)) {
        return false;
    }

    identity_ = created;
    out_identity = created;
    return true;
}

std::optional<ServerIdentity> TrustStore::get_identity() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return identity_;
}

bool TrustStore::update_server_name(std::string_view new_server_name, std::string& out_error) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!identity_.has_value()) {
        out_error = "Identity not loaded";
        return false;
    }
    if (new_server_name.empty() || new_server_name.size() > 64) {
        out_error = "Invalid server name length";
        return false;
    }
    identity_->server_name = std::string(new_server_name);
    return save_identity_locked(*identity_, out_error);
}

bool TrustStore::save_identity_locked(const ServerIdentity& id, std::string& out_error) const {
    nlohmann::json j = {
        {"version", 1},
        {"serverId", id.server_id},
        {"serverName", id.server_name},
        {"serverHost", id.server_host},
        {"certPem", id.cert_pem},
        {"keyPem", id.key_pem},
    };
    return write_dpapi_json(data_dir_ / "server_identity.dpapi.bin", j, out_error);
}

bool TrustStore::load_devices(std::string& out_error) {
    std::lock_guard<std::mutex> lock(mutex_);
    devices_.clear();
    const auto path = data_dir_ / "trusted_devices.dpapi.bin";
    if (!std::filesystem::exists(path)) {
        return true;
    }
    nlohmann::json j;
    if (!read_dpapi_json(path, j, out_error)) {
        return false;
    }
    if (!j.is_object() || !j.contains("devices") || !j["devices"].is_array()) {
        out_error = "Invalid trusted_devices format";
        return false;
    }
    for (const auto& item : j["devices"]) {
        if (!item.is_object()) {
            continue;
        }
        TrustedDevice dev;
        dev.device_id = item.value("deviceId", "");
        dev.device_name = item.value("deviceName", "");
        dev.device_secret_base64url = item.value("deviceSecret", "");
        dev.paired_at_ms = item.value("pairedAtMs", std::int64_t{0});
        dev.last_seen_at_ms = item.value("lastSeenAtMs", std::int64_t{0});
        if (clipqs::protocol::is_valid_identifier(dev.device_id) &&
            !dev.device_secret_base64url.empty()) {
            devices_.push_back(std::move(dev));
        }
    }
    return true;
}

std::vector<TrustedDevice> TrustStore::list_devices() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return devices_;
}

std::optional<TrustedDevice> TrustStore::find_device(std::string_view device_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& d : devices_) {
        if (d.device_id == device_id) {
            return d;
        }
    }
    return std::nullopt;
}

bool TrustStore::upsert_device(const TrustedDevice& device, std::string& out_error) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = std::find_if(devices_.begin(), devices_.end(), [&](const TrustedDevice& d) {
        return d.device_id == device.device_id;
    });
    if (it != devices_.end()) {
        secure_wipe_string(it->device_secret_base64url);
        *it = device;
    } else {
        devices_.push_back(device);
    }
    return save_devices_locked(out_error);
}

bool TrustStore::touch_device_last_seen(std::string_view device_id, std::int64_t ts_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& d : devices_) {
        if (d.device_id == device_id) {
            d.last_seen_at_ms = ts_ms;
            std::string err;
            return save_devices_locked(err);
        }
    }
    return false;
}

bool TrustStore::revoke_device(std::string_view device_id, std::string& out_error) {
    std::lock_guard<std::mutex> lock(mutex_);
    bool found = false;
    for (auto it = devices_.begin(); it != devices_.end();) {
        if (it->device_id == device_id) {
            secure_wipe_string(it->device_secret_base64url);
            it = devices_.erase(it);
            found = true;
        } else {
            ++it;
        }
    }
    if (!found) {
        return true;
    }
    return save_devices_locked(out_error);
}

bool TrustStore::revoke_all_devices(std::string& out_error) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& d : devices_) {
        secure_wipe_string(d.device_secret_base64url);
    }
    devices_.clear();
    return save_devices_locked(out_error);
}

bool TrustStore::save_devices_locked(std::string& out_error) const {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& d : devices_) {
        arr.push_back({
            {"deviceId", d.device_id},
            {"deviceName", d.device_name},
            {"deviceSecret", d.device_secret_base64url},
            {"pairedAtMs", d.paired_at_ms},
            {"lastSeenAtMs", d.last_seen_at_ms},
        });
    }
    nlohmann::json root = {
        {"version", 1},
        {"devices", arr},
    };
    return write_dpapi_json(data_dir_ / "trusted_devices.dpapi.bin", root, out_error);
}

AppSettings TrustStore::load_settings() const {
    AppSettings settings;
    std::vector<std::uint8_t> raw;
    std::string err;
    if (!read_file_bytes(data_dir_ / "settings.json", raw, err)) {
        return settings;
    }
    try {
        std::string_view sv(reinterpret_cast<const char*>(raw.data()), raw.size());
        auto j = nlohmann::json::parse(sv);
        settings.start_with_windows = j.value("startWithWindows", false);
        settings.minimize_to_tray = j.value("minimizeToTray", true);
        settings.require_receive_confirmation = j.value("requireReceiveConfirmation", false);
        settings.enable_global_hotkey = j.value("enableGlobalHotkey", true);
        const std::uint32_t mods = j.value("hotkeyModifiers", static_cast<std::uint32_t>(0x0002U | 0x0001U));
        const std::uint32_t vk = j.value("hotkeyVk", static_cast<std::uint32_t>('8'));
        constexpr std::uint32_t kAllowedMods = 0x0001U | 0x0002U | 0x0004U;
        if ((mods & ~kAllowedMods) == 0 && (mods & kAllowedMods) != 0 && vk >= 0x08U && vk <= 0xFEU) {
            settings.hotkey_modifiers = mods;
            settings.hotkey_vk = vk;
        }
        int port = j.value("configuredPort", static_cast<int>(clipqs::protocol::kDefaultPort));
        if (port >= 1024 && port <= 65535) {
            settings.configured_port = static_cast<std::uint16_t>(port);
        }
        settings.auto_port_fallback = j.value("autoPortFallback", true);
        settings.auto_check_updates = j.value("autoCheckUpdates", true);
        settings.last_update_check_ms = j.value("lastUpdateCheckMs", static_cast<std::int64_t>(0));
    } catch (...) {
    }
    return settings;
}

bool TrustStore::save_settings(const AppSettings& settings, std::string& out_error) const {
    nlohmann::json j = {
        {"version", 1},
        {"startWithWindows", settings.start_with_windows},
        {"minimizeToTray", settings.minimize_to_tray},
        {"requireReceiveConfirmation", settings.require_receive_confirmation},
        {"enableGlobalHotkey", settings.enable_global_hotkey},
        {"hotkeyModifiers", settings.hotkey_modifiers},
        {"hotkeyVk", settings.hotkey_vk},
        {"configuredPort", settings.configured_port},
        {"autoPortFallback", settings.auto_port_fallback},
        {"autoCheckUpdates", settings.auto_check_updates},
        {"lastUpdateCheckMs", settings.last_update_check_ms},
    };
    const std::string dumped = j.dump(2);
    return atomic_write_file(
        data_dir_ / "settings.json",
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(dumped.data()), dumped.size()),
        out_error);
}

ActivePairingSession TrustStore::begin_pairing(std::uint64_t ttl_seconds) {
    std::lock_guard<std::mutex> lock(mutex_);
    secure_wipe_string(pairing_.pairing_token);
    const std::int64_t now = now_unix_ms();
    pairing_.pairing_token = generate_random_token_base64url(32);
    pairing_.created_at_ms = now;
    pairing_.expires_at_ms = now + static_cast<std::int64_t>(ttl_seconds) * 1000LL;
    pairing_.active = true;
    pairing_.used = false;
    pairing_.failed_attempts = 0;
    pairing_.generation = ++pairing_generation_seq_;
    return pairing_;
}

void TrustStore::cancel_pairing() {
    std::lock_guard<std::mutex> lock(mutex_);
    secure_wipe_string(pairing_.pairing_token);
    pairing_.active = false;
    pairing_.used = true;
    pairing_.failed_attempts = 0;
    pairing_.generation = ++pairing_generation_seq_;
}

std::optional<ActivePairingSession> TrustStore::current_pairing_snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!pairing_.active || pairing_.used) {
        return std::nullopt;
    }
    if (now_unix_ms() > pairing_.expires_at_ms) {
        return std::nullopt;
    }
    return pairing_;
}

PairingCompleteResponse TrustStore::complete_pairing(
    const PairingCompleteRequest& req,
    const PairingApprovalCallback& approval_cb) {
    PairingCompleteResponse resp;

    if (req.protocol_version != clipqs::protocol::kProtocolVersion) {
        resp.http_status = 400;
        resp.error_code = "ERR_UNSUPPORTED_VERSION";
        resp.error_message = "Unsupported protocolVersion";
        return resp;
    }
    if (!clipqs::protocol::is_valid_identifier(req.client_device_id) ||
        req.client_name.empty() || req.client_name.size() > 128 ||
        req.pairing_token.empty()) {
        resp.http_status = 400;
        resp.error_code = "ERR_MALFORMED_MESSAGE";
        resp.error_message = "Invalid clientDeviceId, clientName, or pairingToken";
        return resp;
    }

    ServerIdentity id_copy;
    std::uint64_t captured_gen = 0;
    std::int64_t captured_expires_at_ms = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!identity_.has_value()) {
            resp.http_status = 500;
            resp.error_code = "ERR_INTERNAL";
            resp.error_message = "Server identity not initialized";
            return resp;
        }
        id_copy = *identity_;

        if (!pairing_.active || pairing_.used || pairing_.pairing_token.empty()) {
            resp.http_status = 403;
            resp.error_code = "ERR_PAIRING_INVALID";
            resp.error_message = "No active pairing session";
            return resp;
        }

        const std::int64_t now = now_unix_ms();
        if (now > pairing_.expires_at_ms) {
            secure_wipe_string(pairing_.pairing_token);
            pairing_.active = false;
            pairing_.used = true;
            resp.http_status = 403;
            resp.error_code = "ERR_PAIRING_EXPIRED";
            resp.error_message = "Pairing session expired";
            return resp;
        }

        if (!constant_time_equal_str(req.pairing_token, pairing_.pairing_token)) {
            ++pairing_.failed_attempts;
            if (pairing_.failed_attempts >= kMaxPairingFailedAttempts) {
                secure_wipe_string(pairing_.pairing_token);
                pairing_.active = false;
                pairing_.used = true;
            }
            resp.http_status = 403;
            resp.error_code = "ERR_PAIRING_INVALID";
            resp.error_message = "Invalid pairingToken";
            return resp;
        }

        // Capture generation & TTL deadline while atomically burning the single-use token.
        captured_gen = pairing_.generation;
        captured_expires_at_ms = pairing_.expires_at_ms;
        secure_wipe_string(pairing_.pairing_token);
        pairing_.active = false;
        pairing_.used = true;
    }

    if (approval_cb) {
        const bool approved = approval_cb(req.client_device_id, req.client_name);
        if (!approved) {
            resp.http_status = 403;
            resp.error_code = "ERR_UNAUTHORIZED";
            resp.error_message = "Pairing rejected by desktop user";
            return resp;
        }
    }

    TrustedDevice dev;
    dev.device_id = req.client_device_id;
    dev.device_name = req.client_name;
    dev.device_secret_base64url = generate_random_token_base64url(32);
    dev.paired_at_ms = now_unix_ms();
    dev.last_seen_at_ms = dev.paired_at_ms;

    std::string persist_err;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::int64_t commit_now = now_unix_ms();
        if (commit_now > captured_expires_at_ms) {
            secure_wipe_string(dev.device_secret_base64url);
            resp.http_status = 403;
            resp.error_code = "ERR_PAIRING_EXPIRED";
            resp.error_message = "Pairing session expired during approval";
            return resp;
        }
        if (!identity_.has_value() || pairing_.generation != captured_gen || pairing_.active) {
            secure_wipe_string(dev.device_secret_base64url);
            resp.http_status = 403;
            resp.error_code = "ERR_PAIRING_INVALID";
            resp.error_message = "Pairing session was cancelled or superseded during approval";
            return resp;
        }
        auto it = std::find_if(devices_.begin(), devices_.end(), [&](const TrustedDevice& d) {
            return d.device_id == dev.device_id;
        });
        if (it != devices_.end()) {
            secure_wipe_string(it->device_secret_base64url);
            *it = dev;
        } else {
            devices_.push_back(dev);
        }
        if (!save_devices_locked(persist_err)) {
            secure_wipe_string(dev.device_secret_base64url);
            resp.http_status = 500;
            resp.error_code = "ERR_INTERNAL";
            resp.error_message = "Failed to persist trusted device";
            return resp;
        }
    }

    resp.ok = true;
    resp.http_status = 200;
    resp.server_id = id_copy.server_id;
    resp.server_name = id_copy.server_name;
    resp.server_host = id_copy.server_host;
    resp.device_secret_base64url = dev.device_secret_base64url;
    secure_wipe_string(dev.device_secret_base64url);
    return resp;
}

void TransferAuthRegistry::register_transfer(
    const std::string& transfer_id,
    const std::string& session_id,
    const std::string& device_id,
    clipqs::protocol::Direction direction,
    const std::string& transfer_token,
    std::int64_t expires_at_ms,
    const std::vector<clipqs::protocol::ClipboardItemMeta>& items) {
    std::lock_guard<std::mutex> lock(mutex_);
    AuthorizedTransferGrant grant;
    grant.transfer_id = transfer_id;
    grant.session_id = session_id;
    grant.device_id = device_id;
    grant.direction = direction;
    grant.transfer_token = transfer_token;
    grant.expires_at_ms = expires_at_ms;
    grant.cancelled = false;
    for (const auto& item : items) {
        if (item.payload_transport == clipqs::protocol::PayloadTransport::Https) {
            TransferItemAuthSpec spec;
            spec.item_id = item.item_id;
            spec.expected_size_bytes = item.size_bytes;
            spec.expected_sha256 = item.sha256;
            spec.mime_type = item.mime_type;
            grant.items.emplace(item.item_id, std::move(spec));
        }
    }
    grants_[transfer_id] = std::move(grant);
}

RouteAuthCheckResult TransferAuthRegistry::begin_item_request(
    HttpRouteMethod method,
    std::string_view transfer_id,
    std::string_view item_id,
    std::string_view device_id,
    std::string_view bearer_token,
    const TrustStore& trust_store) {
    RouteAuthCheckResult res;
    if (device_id.empty() || bearer_token.empty() ||
        !trust_store.find_device(device_id).has_value()) {
        res.http_status = 403;
        res.error_code = "ERR_UNAUTHORIZED";
        res.error_message = "Device not trusted or missing credentials";
        return res;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    auto it = grants_.find(std::string(transfer_id));
    if (it == grants_.end()) {
        res.http_status = 403;
        res.error_code = "ERR_TOKEN_INVALID";
        res.error_message = "Unknown transferId";
        return res;
    }

    AuthorizedTransferGrant& grant = it->second;
    if (grant.cancelled) {
        res.http_status = 403;
        res.error_code = "ERR_CANCELLED";
        res.error_message = "Transfer cancelled";
        return res;
    }
    if (now_unix_ms() > grant.expires_at_ms) {
        res.http_status = 403;
        res.error_code = "ERR_TOKEN_INVALID";
        res.error_message = "Transfer token expired";
        return res;
    }
    if (grant.device_id != device_id ||
        !constant_time_equal_str(bearer_token, grant.transfer_token)) {
        res.http_status = 403;
        res.error_code = "ERR_TOKEN_INVALID";
        res.error_message = "Invalid transferToken or deviceId";
        return res;
    }

    const bool method_allowed =
        (method == HttpRouteMethod::Put &&
         grant.direction == clipqs::protocol::Direction::AndroidToWindows) ||
        (method == HttpRouteMethod::Get &&
         grant.direction == clipqs::protocol::Direction::WindowsToAndroid);
    if (!method_allowed) {
        res.http_status = 403;
        res.error_code = "ERR_TOKEN_INVALID";
        res.error_message = "HTTP method not permitted for transfer direction";
        return res;
    }

    auto item_it = grant.items.find(std::string(item_id));
    if (item_it == grant.items.end()) {
        res.http_status = 404;
        res.error_code = "ERR_TOKEN_INVALID";
        res.error_message = "Unknown itemId for transfer";
        return res;
    }

    TransferItemAuthSpec& spec = item_it->second;
    if (spec.in_flight || spec.completed) {
        res.http_status = 409;
        res.error_code = "ERR_TOKEN_INVALID";
        res.error_message = "Item already transferring or consumed";
        return res;
    }

    spec.in_flight = true;
    res.ok = true;
    res.http_status = 200;
    res.expected_size_bytes = spec.expected_size_bytes;
    res.expected_sha256 = spec.expected_sha256;
    res.mime_type = spec.mime_type;
    res.direction = grant.direction;
    return res;
}

void TransferAuthRegistry::finish_item_request(
    std::string_view transfer_id,
    std::string_view item_id,
    bool succeeded) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = grants_.find(std::string(transfer_id));
    if (it == grants_.end()) {
        return;
    }
    auto item_it = it->second.items.find(std::string(item_id));
    if (item_it == it->second.items.end()) {
        return;
    }
    item_it->second.in_flight = false;
    // Mark consumed even on failure so tampered/partial items cannot be replayed without a new transfer.
    item_it->second.completed = succeeded || true;
}

bool TransferAuthRegistry::authorize_delete(
    std::string_view transfer_id,
    std::string_view device_id,
    std::string_view bearer_token,
    const TrustStore& trust_store,
    std::string& out_error_code,
    std::string& out_error_message) const {
    if (device_id.empty() || bearer_token.empty() ||
        !trust_store.find_device(device_id).has_value()) {
        out_error_code = "ERR_UNAUTHORIZED";
        out_error_message = "Untrusted device";
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = grants_.find(std::string(transfer_id));
    if (it == grants_.end()) {
        out_error_code = "ERR_TOKEN_INVALID";
        out_error_message = "Unknown transferId";
        return false;
    }
    const auto& grant = it->second;
    if (grant.cancelled) {
        out_error_code = "ERR_CANCELLED";
        out_error_message = "Transfer cancelled";
        return false;
    }
    if (now_unix_ms() > grant.expires_at_ms) {
        out_error_code = "ERR_TOKEN_INVALID";
        out_error_message = "Transfer token expired";
        return false;
    }
    if (grant.device_id != device_id ||
        !constant_time_equal_str(bearer_token, grant.transfer_token)) {
        out_error_code = "ERR_TOKEN_INVALID";
        out_error_message = "Invalid token for transfer deletion";
        return false;
    }
    return true;
}

bool TransferAuthRegistry::is_transfer_active_for_io(
    std::string_view transfer_id,
    std::string_view device_id,
    std::string_view session_id,
    const TrustStore& trust_store) const {
    if (transfer_id.empty() || device_id.empty() ||
        !trust_store.find_device(device_id).has_value()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = grants_.find(std::string(transfer_id));
    if (it == grants_.end()) {
        return false;
    }
    const auto& grant = it->second;
    if (grant.cancelled || now_unix_ms() > grant.expires_at_ms || grant.device_id != device_id) {
        return false;
    }
    if (!session_id.empty() && grant.session_id != session_id) {
        return false;
    }
    return true;
}

void TransferAuthRegistry::cancel_transfer(std::string_view transfer_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = grants_.find(std::string(transfer_id));
    if (it != grants_.end()) {
        it->second.cancelled = true;
    }
}

void TransferAuthRegistry::revoke_device_grants(std::string_view device_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = grants_.begin(); it != grants_.end();) {
        if (it->second.device_id == device_id) {
            it = grants_.erase(it);
        } else {
            ++it;
        }
    }
}

void TransferAuthRegistry::revoke_session_grants(std::string_view session_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = grants_.begin(); it != grants_.end();) {
        if (it->second.session_id == session_id) {
            it = grants_.erase(it);
        } else {
            ++it;
        }
    }
}

void TransferAuthRegistry::remove_transfer(std::string_view transfer_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    grants_.erase(std::string(transfer_id));
}

void TransferAuthRegistry::purge_expired(std::int64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = grants_.begin(); it != grants_.end();) {
        if (now_ms > it->second.expires_at_ms + 30000LL) {
            it = grants_.erase(it);
        } else {
            ++it;
        }
    }
}

}  // namespace clipqs::security
