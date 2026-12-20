#include "update/update_manager.hpp"

#include "app_version.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <fstream>
#include <limits>
#include <vector>

namespace clipqs::update {
namespace {

constexpr std::string_view kAllowedDownloadPrefix =
    "https://github.com/codevcn/clipboard-quick-send/releases/download/";
constexpr int kMaxRedirects = 5;

std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string wide_to_utf8(std::wstring_view w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

bool is_valid_sha256_hex(std::string_view s) {
    if (s.size() != 64) return false;
    return std::all_of(s.begin(), s.end(), [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    });
}

bool parse_url_host(std::string_view url, std::string& out_scheme, std::string& out_host) {
    const auto sep = url.find("://");
    if (sep == std::string_view::npos) return false;
    out_scheme = to_lower_ascii(url.substr(0, sep));
    const auto rest = url.substr(sep + 3);
    const auto end = rest.find_first_of("/?#");
    std::string_view authority = (end == std::string_view::npos) ? rest : rest.substr(0, end);
    if (authority.find('@') != std::string_view::npos) return false;
    const auto colon = authority.rfind(':');
    if (colon != std::string_view::npos) {
        authority = authority.substr(0, colon);
    }
    if (authority.empty()) return false;
    out_host = to_lower_ascii(authority);
    return true;
}

bool crack_https_url(
    const std::wstring& url_w,
    std::wstring& out_host,
    INTERNET_PORT& out_port,
    std::wstring& out_path_query,
    bool& out_is_https) {
    URL_COMPONENTS uc = {};
    uc.dwStructSize = sizeof(uc);
    wchar_t host_buf[256] = {};
    wchar_t path_buf[2048] = {};
    wchar_t extra_buf[1024] = {};
    uc.lpszHostName = host_buf;
    uc.dwHostNameLength = static_cast<DWORD>(std::size(host_buf));
    uc.lpszUrlPath = path_buf;
    uc.dwUrlPathLength = static_cast<DWORD>(std::size(path_buf));
    uc.lpszExtraInfo = extra_buf;
    uc.dwExtraInfoLength = static_cast<DWORD>(std::size(extra_buf));
    if (!WinHttpCrackUrl(url_w.c_str(), static_cast<DWORD>(url_w.size()), 0, &uc)) {
        return false;
    }
    out_is_https = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    out_host.assign(uc.lpszHostName, uc.dwHostNameLength);
    out_port = uc.nPort;
    out_path_query.assign(uc.lpszUrlPath, uc.dwUrlPathLength);
    out_path_query.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    if (out_path_query.empty()) out_path_query = L"/";
    return true;
}

struct WinHttpHandle {
    HINTERNET h = nullptr;
    ~WinHttpHandle() {
        if (h) WinHttpCloseHandle(h);
    }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
    explicit WinHttpHandle(HINTERNET handle = nullptr) : h(handle) {}
};

std::string bytes_to_hex_lower(const std::uint8_t* data, std::size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(len * 2, '0');
    for (std::size_t i = 0; i < len; ++i) {
        out[i * 2] = kHex[(data[i] >> 4) & 0xF];
        out[i * 2 + 1] = kHex[data[i] & 0xF];
    }
    return out;
}

std::filesystem::path temp_updates_dir() {
    std::error_code ec;
    auto base = std::filesystem::temp_directory_path(ec);
    if (ec || base.empty()) {
        return {};
    }
    return base;
}

}  // namespace

std::optional<SemVer> parse_semver(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
    if (!text.empty() && (text.front() == 'v' || text.front() == 'V')) text.remove_prefix(1);
    if (text.empty()) return std::nullopt;

    auto read_num = [&](int& out) -> bool {
        if (text.empty() || !std::isdigit(static_cast<unsigned char>(text.front()))) return false;
        long long val = 0;
        while (!text.empty() && std::isdigit(static_cast<unsigned char>(text.front()))) {
            val = val * 10 + (text.front() - '0');
            if (val > 999999LL) return false;
            text.remove_prefix(1);
        }
        out = static_cast<int>(val);
        return true;
    };

    SemVer v;
    if (!read_num(v.major)) return std::nullopt;
    if (text.empty() || text.front() != '.') return std::nullopt;
    text.remove_prefix(1);
    if (!read_num(v.minor)) return std::nullopt;
    if (!text.empty() && text.front() == '.') {
        text.remove_prefix(1);
        if (!read_num(v.patch)) return std::nullopt;
    }
    if (!text.empty()) return std::nullopt;
    return v;
}

bool is_newer_semver(std::string_view candidate, std::string_view current) {
    const auto a = parse_semver(candidate);
    const auto b = parse_semver(current);
    if (!a.has_value() || !b.has_value()) return false;
    if (a->major != b->major) return a->major > b->major;
    if (a->minor != b->minor) return a->minor > b->minor;
    return a->patch > b->patch;
}

bool is_cooldown_elapsed(std::int64_t now_ms, std::int64_t last_check_ms, std::int64_t cooldown_ms) {
    if (last_check_ms <= 0 || now_ms < last_check_ms) return true;
    return (now_ms - last_check_ms) >= cooldown_ms;
}

bool is_allowed_download_url(std::string_view url, bool allow_loopback_for_test) {
    std::string scheme, host;
    if (!parse_url_host(url, scheme, host)) return false;
    if (allow_loopback_for_test && (host == "127.0.0.1" || host == "localhost")) {
        return true;
    }
    return scheme == "https" &&
           url.starts_with(kAllowedDownloadPrefix) &&
           url.find("..") == std::string_view::npos;
}

bool is_allowed_redirect_url(std::string_view url, bool manifest_mode, bool allow_loopback_for_test) {
    std::string scheme, host;
    if (!parse_url_host(url, scheme, host)) return false;
    if (allow_loopback_for_test && (host == "127.0.0.1" || host == "localhost")) {
        return true;
    }
    if (scheme != "https") return false;
    if (manifest_mode) {
        return host == "raw.githubusercontent.com";
    }
    return host == "github.com" ||
           host == "objects.githubusercontent.com" ||
           host == "release-assets.githubusercontent.com";
}

std::string sanitize_notes(std::string_view raw) {
    std::string out;
    out.reserve((std::min<std::size_t>)(raw.size(), 600));
    for (unsigned char c : raw) {
        if (out.size() >= 600) break;
        if (c == '\n' || c == '\r' || c == '\t' || c >= 0x20) {
            out.push_back(static_cast<char>(c));
        }
    }
    while (!out.empty() && (out.front() == ' ' || out.front() == '\t' || out.front() == '\r' || out.front() == '\n')) {
        out.erase(out.begin());
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '\t' || out.back() == '\r' || out.back() == '\n')) {
        out.pop_back();
    }
    return out;
}

std::optional<WindowsUpdateInfo> parse_update_manifest_json(
    std::string_view json_text,
    bool allow_loopback_for_test) {
    if (json_text.empty() || json_text.size() > kMaxManifestBytes) {
        return std::nullopt;
    }
    try {
        const auto root = nlohmann::json::parse(json_text);
        if (!root.is_object()) return std::nullopt;
        if (!root.contains("schemaVersion") || !root["schemaVersion"].is_number_integer() ||
            root["schemaVersion"].get<int>() != 1) {
            return std::nullopt;
        }
        if (!root.contains("windows") || !root["windows"].is_object()) {
            return std::nullopt;
        }
        const auto& w = root["windows"];
        if (!w.contains("version") || !w["version"].is_string() ||
            !w.contains("downloadUrl") || !w["downloadUrl"].is_string() ||
            !w.contains("sha256") || !w["sha256"].is_string() ||
            !w.contains("sizeBytes") || !w["sizeBytes"].is_number_unsigned()) {
            return std::nullopt;
        }

        WindowsUpdateInfo info;
        info.version = w["version"].get<std::string>();
        info.download_url = w["downloadUrl"].get<std::string>();
        info.sha256_hex = to_lower_ascii(w["sha256"].get<std::string>());
        info.size_bytes = w["sizeBytes"].get<std::uint64_t>();
        info.min_protocol_version = root.value("minProtocolVersion", 1);
        if (w.contains("notes") && w["notes"].is_string()) {
            info.notes = sanitize_notes(w["notes"].get<std::string>());
        }

        if (!parse_semver(info.version).has_value()) return std::nullopt;
        if (!is_allowed_download_url(info.download_url, allow_loopback_for_test)) return std::nullopt;
        if (!is_valid_sha256_hex(info.sha256_hex)) return std::nullopt;
        if (info.size_bytes == 0 || info.size_bytes > kMaxInstallerBytes) return std::nullopt;
        return info;
    } catch (...) {
        return std::nullopt;
    }
}

UpdateCheckResult evaluate_manifest_against_current(
    std::string_view json_text,
    std::string_view current_version,
    bool allow_loopback_for_test) {
    auto parsed = parse_update_manifest_json(json_text, allow_loopback_for_test);
    if (!parsed.has_value()) {
        return {UpdateCheckStatus::Error, std::nullopt, "Dữ liệu cập nhật không hợp lệ."};
    }
    if (is_newer_semver(parsed->version, current_version)) {
        return {UpdateCheckStatus::UpdateAvailable, std::move(*parsed), ""};
    }
    return {
        UpdateCheckStatus::UpToDate,
        std::nullopt,
        "Bạn đang dùng phiên bản mới nhất (v" + std::string(current_version) + ")."};
}

bool compute_file_sha256_hex(const std::filesystem::path& path, std::string& out_hex) {
    out_hex.clear();
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) return false;

    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
        return false;
    }
    BCRYPT_HASH_HANDLE hash = nullptr;
    DWORD obj_len = 0, cb_data = 0;
    bool ok = false;
    if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_len), sizeof(obj_len), &cb_data, 0) == 0 &&
        obj_len > 0) {
        std::vector<UCHAR> hash_obj(obj_len);
        if (BCryptCreateHash(alg, &hash, hash_obj.data(), obj_len, nullptr, 0, 0) == 0) {
            std::array<char, 65536> buf{};
            bool read_ok = true;
            while (ifs) {
                ifs.read(buf.data(), static_cast<std::streamsize>(buf.size()));
                const auto got = ifs.gcount();
                if (got > 0) {
                    if (BCryptHashData(hash, reinterpret_cast<PUCHAR>(buf.data()), static_cast<ULONG>(got), 0) != 0) {
                        read_ok = false;
                        break;
                    }
                }
            }
            if (read_ok && ifs.eof()) {
                std::array<std::uint8_t, 32> digest{};
                if (BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) == 0) {
                    out_hex = bytes_to_hex_lower(digest.data(), digest.size());
                    ok = true;
                }
            }
            BCryptDestroyHash(hash);
        }
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

UpdateCheckResult check_for_update(
    std::string_view current_version,
    const std::atomic<bool>& cancel_flag,
    std::string_view manifest_url) {
    if (!is_allowed_redirect_url(manifest_url, true, false)) {
        return {UpdateCheckStatus::Error, std::nullopt, "Nguồn kiểm tra cập nhật không hợp lệ."};
    }
    const std::wstring ua = L"ClipboardQuickSend-Windows/" + utf8_to_wide(CLIPQS_VERSION_STR);
    WinHttpHandle session(WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session.h) {
        return {UpdateCheckStatus::Error, std::nullopt, "Không thể khởi tạo kết nối HTTPS."};
    }
    WinHttpSetTimeouts(session.h, 5000, 5000, 8000, 8000);

    std::wstring host, path_query;
    INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
    bool is_https = false;
    if (!crack_https_url(utf8_to_wide(manifest_url), host, port, path_query, is_https) || !is_https) {
        return {UpdateCheckStatus::Error, std::nullopt, "Địa chỉ kiểm tra cập nhật không hợp lệ."};
    }

    WinHttpHandle conn(WinHttpConnect(session.h, host.c_str(), port, 0));
    if (!conn.h) {
        return {UpdateCheckStatus::Error, std::nullopt, "Không kiểm tra được cập nhật — kiểm tra kết nối Internet."};
    }
    WinHttpHandle req(WinHttpOpenRequest(
        conn.h, L"GET", path_query.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!req.h) {
        return {UpdateCheckStatus::Error, std::nullopt, "Không kiểm tra được cập nhật."};
    }
    DWORD no_redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(req.h, WINHTTP_OPTION_REDIRECT_POLICY, &no_redirect, sizeof(no_redirect));

    if (cancel_flag.load() ||
        !WinHttpSendRequest(req.h, L"Accept: application/json\r\n", -1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req.h, nullptr)) {
        return {UpdateCheckStatus::Error, std::nullopt, "Không kiểm tra được cập nhật — kiểm tra kết nối Internet."};
    }

    DWORD status_code = 0, sz = sizeof(status_code);
    WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status_code, &sz, WINHTTP_NO_HEADER_INDEX);
    if (status_code != 200) {
        return {UpdateCheckStatus::Error, std::nullopt, "Không thể kiểm tra cập nhật (HTTP " + std::to_string(status_code) + ")."};
    }

    std::string body;
    body.reserve(4096);
    std::array<char, 8192> buf{};
    DWORD read = 0;
    while (!cancel_flag.load()) {
        if (!WinHttpReadData(req.h, buf.data(), static_cast<DWORD>(buf.size()), &read)) {
            return {UpdateCheckStatus::Error, std::nullopt, "Đọc thông tin cập nhật bị gián đoạn."};
        }
        if (read == 0) break;
        if (body.size() + read > kMaxManifestBytes) {
            return {UpdateCheckStatus::Error, std::nullopt, "Tệp thông tin cập nhật quá lớn."};
        }
        body.append(buf.data(), read);
    }
    if (cancel_flag.load()) {
        return {UpdateCheckStatus::Error, std::nullopt, "Đã hủy kiểm tra cập nhật."};
    }
    return evaluate_manifest_against_current(body, current_version, false);
}

UpdateDownloadResult download_and_verify_installer(
    const WindowsUpdateInfo& info,
    const std::function<void(int percent)>& on_progress,
    const std::atomic<bool>& cancel_flag) {
    if (!is_allowed_download_url(info.download_url, false)) {
        return {UpdateDownloadStatus::Error, {}, "Liên kết tải không thuộc kho chính thức."};
    }
    const auto temp_dir = temp_updates_dir();
    if (temp_dir.empty()) {
        return {UpdateDownloadStatus::Error, {}, "Không xác định được thư mục tạm để tải bản cập nhật."};
    }

    const std::string safe_ver = [&]() {
        std::string out;
        for (char c : info.version) {
            if (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-') out.push_back(c);
        }
        return out.empty() ? std::string("latest") : out;
    }();
    const auto final_path = temp_dir / ("ClipboardQuickSend-Update-" + safe_ver + ".exe");
    const auto part_path = temp_dir / ("ClipboardQuickSend-Update-" + safe_ver + ".exe.part");
    std::error_code ec;
    std::filesystem::remove(part_path, ec);
    std::filesystem::remove(final_path, ec);

    const std::wstring ua = L"ClipboardQuickSend-Windows/" + utf8_to_wide(CLIPQS_VERSION_STR);
    WinHttpHandle session(WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session.h) {
        return {UpdateDownloadStatus::Error, {}, "Không thể khởi tạo kết nối tải."};
    }
    WinHttpSetTimeouts(session.h, 8000, 8000, 15000, 30000);

    std::string current_url = info.download_url;
    for (int hop = 0; hop <= kMaxRedirects; ++hop) {
        if (cancel_flag.load()) {
            std::filesystem::remove(part_path, ec);
            return {UpdateDownloadStatus::Cancelled, {}, "Đã hủy tải bản cập nhật."};
        }
        std::wstring host, path_query;
        INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
        bool is_https = false;
        if (!crack_https_url(utf8_to_wide(current_url), host, port, path_query, is_https) || !is_https ||
            !is_allowed_redirect_url(current_url, false, false)) {
            return {UpdateDownloadStatus::Error, {}, "Liên kết chuyển hướng tải không hợp lệ."};
        }

        WinHttpHandle conn(WinHttpConnect(session.h, host.c_str(), port, 0));
        if (!conn.h) {
            return {UpdateDownloadStatus::Error, {}, "Không kết nối được máy chủ tải bản cập nhật."};
        }
        WinHttpHandle req(WinHttpOpenRequest(
            conn.h, L"GET", path_query.c_str(), nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
        if (!req.h) {
            return {UpdateDownloadStatus::Error, {}, "Không tạo được yêu cầu tải."};
        }
        DWORD no_redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(req.h, WINHTTP_OPTION_REDIRECT_POLICY, &no_redirect, sizeof(no_redirect));

        if (!WinHttpSendRequest(req.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(req.h, nullptr)) {
            return {UpdateDownloadStatus::Error, {}, "Tải bản cập nhật bị gián đoạn — hãy thử lại."};
        }

        DWORD status_code = 0, sz = sizeof(status_code);
        WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status_code, &sz, WINHTTP_NO_HEADER_INDEX);
        if (status_code == 301 || status_code == 302 || status_code == 303 || status_code == 307 || status_code == 308) {
            if (hop == kMaxRedirects) {
                return {UpdateDownloadStatus::Error, {}, "Quá nhiều lượt chuyển hướng khi tải."};
            }
            DWORD loc_len = 0;
            WinHttpQueryHeaders(req.h, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &loc_len, WINHTTP_NO_HEADER_INDEX);
            if (loc_len == 0) {
                return {UpdateDownloadStatus::Error, {}, "Phản hồi chuyển hướng thiếu Location."};
            }
            std::wstring loc_w(loc_len / sizeof(wchar_t), L'\0');
            if (!WinHttpQueryHeaders(req.h, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, loc_w.data(), &loc_len, WINHTTP_NO_HEADER_INDEX)) {
                return {UpdateDownloadStatus::Error, {}, "Không đọc được Location chuyển hướng."};
            }
            while (!loc_w.empty() && loc_w.back() == L'\0') loc_w.pop_back();
            current_url = wide_to_utf8(loc_w);
            if (!is_allowed_redirect_url(current_url, false, false)) {
                return {UpdateDownloadStatus::Error, {}, "Chuyển hướng tải bị chặn vì không thuộc máy chủ GitHub tin cậy."};
            }
            continue;
        }
        if (status_code != 200) {
            return {UpdateDownloadStatus::Error, {}, "Tải bản cập nhật thất bại (HTTP " + std::to_string(status_code) + ")."};
        }

        std::ofstream ofs(part_path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return {UpdateDownloadStatus::Error, {}, "Không thể tạo tệp tạm để lưu bản cập nhật."};
        }

        std::array<char, 65536> buf{};
        std::uint64_t total = 0;
        int last_pct = -1;
        DWORD read = 0;
        while (true) {
            if (cancel_flag.load()) {
                ofs.close();
                std::filesystem::remove(part_path, ec);
                return {UpdateDownloadStatus::Cancelled, {}, "Đã hủy tải bản cập nhật."};
            }
            if (!WinHttpReadData(req.h, buf.data(), static_cast<DWORD>(buf.size()), &read)) {
                ofs.close();
                std::filesystem::remove(part_path, ec);
                return {UpdateDownloadStatus::Error, {}, "Tải bản cập nhật bị gián đoạn."};
            }
            if (read == 0) break;
            total += read;
            if (total > kMaxInstallerBytes || total > info.size_bytes) {
                ofs.close();
                std::filesystem::remove(part_path, ec);
                return {UpdateDownloadStatus::Error, {}, "Tệp tải về vượt quá kích thước dự kiến."};
            }
            ofs.write(buf.data(), static_cast<std::streamsize>(read));
            if (!ofs) {
                ofs.close();
                std::filesystem::remove(part_path, ec);
                return {UpdateDownloadStatus::Error, {}, "Không thể ghi tệp cập nhật."};
            }
            const int pct = static_cast<int>((std::min<std::uint64_t>)(99ULL, (total * 100ULL) / (std::max<std::uint64_t>)(1ULL, info.size_bytes)));
            if (pct != last_pct) {
                last_pct = pct;
                if (on_progress) on_progress(pct);
            }
        }
        ofs.close();

        if (total != info.size_bytes) {
            std::filesystem::remove(part_path, ec);
            return {UpdateDownloadStatus::Error, {}, "Kích thước bộ cài không khớp với manifest."};
        }

        std::string actual_sha;
        if (!compute_file_sha256_hex(part_path, actual_sha) || actual_sha != info.sha256_hex) {
            std::filesystem::remove(part_path, ec);
            return {UpdateDownloadStatus::Error, {}, "Kiểm tra SHA-256 thất bại — đã xóa tệp cập nhật."};
        }

        std::filesystem::rename(part_path, final_path, ec);
        if (ec) {
            std::filesystem::remove(part_path, ec);
            return {UpdateDownloadStatus::Error, {}, "Không thể hoàn tất tệp cài đặt."};
        }
        if (on_progress) on_progress(100);
        return {UpdateDownloadStatus::Verified, final_path, ""};
    }

    std::filesystem::remove(part_path, ec);
    return {UpdateDownloadStatus::Error, {}, "Không thể hoàn tất tải bản cập nhật."};
}

void cleanup_stale_update_files() {
    const auto temp_dir = temp_updates_dir();
    if (temp_dir.empty()) return;
    std::wstring base = temp_dir.wstring();
    if (!base.empty() && base.back() != L'\\' && base.back() != L'/') {
        base.push_back(L'\\');
    }
    const std::wstring pattern = base + L"ClipboardQuickSend-Update-*";
    WIN32_FIND_DATAW ffd = {};
    HANDLE fh = FindFirstFileW(pattern.c_str(), &ffd);
    if (fh == INVALID_HANDLE_VALUE) return;

    FILETIME now_ft = {};
    GetSystemTimeAsFileTime(&now_ft);
    ULARGE_INTEGER now_u = {};
    now_u.LowPart = now_ft.dwLowDateTime;
    now_u.HighPart = now_ft.dwHighDateTime;
    constexpr unsigned long long kOneHourTicks = 3600ULL * 10000000ULL;

    std::size_t visited = 0;
    do {
        if (++visited > 256) break;
        if (ffd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) {
            continue;
        }
        const std::wstring name(ffd.cFileName);
        const bool is_part = name.size() >= 5 && name.compare(name.size() - 5, 5, L".part") == 0;
        ULARGE_INTEGER ft_u = {};
        ft_u.LowPart = ffd.ftLastWriteTime.dwLowDateTime;
        ft_u.HighPart = ffd.ftLastWriteTime.dwHighDateTime;
        const bool is_stale = now_u.QuadPart > ft_u.QuadPart && (now_u.QuadPart - ft_u.QuadPart) > kOneHourTicks;
        if (is_part || is_stale) {
            const std::wstring full = base + name;
            DeleteFileW(full.c_str());
        }
    } while (FindNextFileW(fh, &ffd));
    FindClose(fh);
}

}  // namespace clipqs::update
