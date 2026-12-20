#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace clipqs::update {

inline constexpr std::string_view kManifestUrl =
    "https://raw.githubusercontent.com/codevcn/clipboard-quick-send/main/update-manifest.json";
inline constexpr std::int64_t kAutoCheckCooldownMs = 12LL * 60LL * 60LL * 1000LL;
inline constexpr std::uint64_t kMaxManifestBytes = 64ULL * 1024ULL;
inline constexpr std::uint64_t kMaxInstallerBytes = 50ULL * 1024ULL * 1024ULL;

struct SemVer {
    int major = 0;
    int minor = 0;
    int patch = 0;
};

struct WindowsUpdateInfo {
    std::string version;
    std::string download_url;
    std::string sha256_hex;
    std::uint64_t size_bytes = 0;
    std::string notes;
    int min_protocol_version = 1;
};

enum class UpdateCheckStatus {
    UpdateAvailable,
    UpToDate,
    Error
};

struct UpdateCheckResult {
    UpdateCheckStatus status = UpdateCheckStatus::Error;
    std::optional<WindowsUpdateInfo> info;
    std::string message;
};

enum class UpdateDownloadStatus {
    Verified,
    Cancelled,
    Error
};

struct UpdateDownloadResult {
    UpdateDownloadStatus status = UpdateDownloadStatus::Error;
    std::filesystem::path installer_path;
    std::string message;
};

// Pure helpers (directly unit-testable without Internet)
std::optional<SemVer> parse_semver(std::string_view text);
bool is_newer_semver(std::string_view candidate, std::string_view current);
bool is_cooldown_elapsed(std::int64_t now_ms, std::int64_t last_check_ms, std::int64_t cooldown_ms = kAutoCheckCooldownMs);
bool is_allowed_download_url(std::string_view url, bool allow_loopback_for_test = false);
bool is_allowed_redirect_url(std::string_view url, bool manifest_mode, bool allow_loopback_for_test = false);
std::string sanitize_notes(std::string_view raw);
std::optional<WindowsUpdateInfo> parse_update_manifest_json(
    std::string_view json_text,
    bool allow_loopback_for_test = false);
UpdateCheckResult evaluate_manifest_against_current(
    std::string_view json_text,
    std::string_view current_version,
    bool allow_loopback_for_test = false);
bool compute_file_sha256_hex(const std::filesystem::path& path, std::string& out_hex);

// Network operations using WinHTTP + Windows root CA store (isolated from LAN OpenSSL pinning)
UpdateCheckResult check_for_update(
    std::string_view current_version,
    const std::atomic<bool>& cancel_flag,
    std::string_view manifest_url = kManifestUrl);

UpdateDownloadResult download_and_verify_installer(
    const WindowsUpdateInfo& info,
    const std::function<void(int percent)>& on_progress,
    const std::atomic<bool>& cancel_flag);

void cleanup_stale_update_files();

}  // namespace clipqs::update
