#include "clipboard/temp_transfer_storage.hpp"

#include "protocol/protocol_codec.hpp"
#include "protocol/protocol_types.hpp"
#include "security/crypto_win.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cwchar>

namespace clipqs::clipboard {
namespace {

bool is_windows_reserved_device_name(std::string_view s) {
    const auto dot_pos = s.find('.');
    std::string_view stem = (dot_pos == std::string_view::npos) ? s : s.substr(0, dot_pos);
    std::string upper;
    upper.reserve(stem.size());
    for (unsigned char c : stem) {
        upper.push_back(static_cast<char>(std::toupper(c)));
    }
    if (upper == "CON" || upper == "PRN" || upper == "AUX" || upper == "NUL" ||
        upper == "CONIN$" || upper == "CONOUT$") {
        return true;
    }
    if (upper.size() == 4 &&
        (upper.rfind("COM", 0) == 0 || upper.rfind("LPT", 0) == 0) &&
        upper[3] >= '1' && upper[3] <= '9') {
        return true;
    }
    return false;
}

bool is_safe_segment(std::string_view s, std::size_t max_len = 128) {
    if (!clipqs::protocol::is_valid_identifier(s, max_len)) {
        return false;
    }
    if (s == "." || s == ".." ||
        s.find('/') != std::string_view::npos ||
        s.find('\\') != std::string_view::npos ||
        s.find(':') != std::string_view::npos) {
        return false;
    }
    if (is_windows_reserved_device_name(s)) {
        return false;
    }
    return true;
}

std::string canonical_transfer_dir_name(std::string_view transfer_id) {
    const auto span = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(transfer_id.data()),
        transfer_id.size());
    return "tr_" + clipqs::security::sha256_hex(span).substr(0, 32);
}

std::string canonical_item_file_name(std::string_view transfer_id, std::string_view item_id) {
    std::string key;
    key.reserve(transfer_id.size() + 1 + item_id.size());
    key.append(transfer_id);
    key.push_back('\n');
    key.append(item_id);
    const auto span = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(key.data()),
        key.size());
    return "it_" + clipqs::security::sha256_hex(span).substr(0, 32) + ".bin";
}

bool is_contained_child(const std::filesystem::path& root, const std::filesystem::path& candidate) {
    auto root_norm = root.lexically_normal();
    if (root_norm.filename().empty() && root_norm.has_parent_path()) {
        root_norm = root_norm.parent_path();
    }
    const auto cand_norm = candidate.lexically_normal();
    auto rit = root_norm.begin();
    auto cit = cand_norm.begin();
    for (; rit != root_norm.end(); ++rit, ++cit) {
        if (cit == cand_norm.end() || *rit != *cit) {
            return false;
        }
    }
    if (cit == cand_norm.end()) {
        return false;
    }
    for (auto rem = cit; rem != cand_norm.end(); ++rem) {
        if (*rem == ".." || *rem == ".") {
            return false;
        }
    }
    return true;
}

struct FindHandleGuard {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~FindHandleGuard() {
        if (h != INVALID_HANDLE_VALUE) {
            FindClose(h);
        }
    }
    FindHandleGuard(const FindHandleGuard&) = delete;
    FindHandleGuard& operator=(const FindHandleGuard&) = delete;
    explicit FindHandleGuard(HANDLE handle = INVALID_HANDLE_VALUE) : h(handle) {}
};

void delete_file_win32(const std::wstring& path, DWORD attrs) {
    if (attrs & FILE_ATTRIBUTE_READONLY) {
        SetFileAttributesW(path.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
    }
    DeleteFileW(path.c_str());
}

// Pure Win32 bounded recursive removal — avoids GCC 15.2 libstdc++ std::filesystem::remove_all()
// infinite-loop bug on Windows (PR libstdc++/127555). Never follows reparse points/symlinks.
void remove_tree_win32(
    const std::wstring& path,
    int depth,
    int max_depth,
    std::size_t& entries_visited,
    std::size_t max_entries) {
    if (path.empty() || depth > max_depth || entries_visited >= max_entries) {
        return;
    }
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        return;
    }
    if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
        if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
            RemoveDirectoryW(path.c_str());
        } else {
            delete_file_win32(path, attrs);
        }
        return;
    }
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        delete_file_win32(path, attrs);
        return;
    }

    std::wstring pattern = path;
    if (!pattern.empty() && pattern.back() != L'\\' && pattern.back() != L'/') {
        pattern.push_back(L'\\');
    }
    pattern.push_back(L'*');

    WIN32_FIND_DATAW ffd = {};
    FindHandleGuard fh(FindFirstFileW(pattern.c_str(), &ffd));
    if (fh.h != INVALID_HANDLE_VALUE) {
        std::wstring base = path;
        if (!base.empty() && base.back() != L'\\' && base.back() != L'/') {
            base.push_back(L'\\');
        }
        do {
            if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) {
                continue;
            }
            if (++entries_visited > max_entries) {
                break;
            }
            const std::wstring child = base + ffd.cFileName;
            if (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    RemoveDirectoryW(child.c_str());
                } else {
                    delete_file_win32(child, ffd.dwFileAttributes);
                }
            } else if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                remove_tree_win32(child, depth + 1, max_depth, entries_visited, max_entries);
            } else {
                delete_file_win32(child, ffd.dwFileAttributes);
            }
        } while (FindNextFileW(fh.h, &ffd));
    }

    if (attrs & FILE_ATTRIBUTE_READONLY) {
        SetFileAttributesW(path.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
    }
    RemoveDirectoryW(path.c_str());
}

void remove_tree_bounded(const std::filesystem::path& path, int max_depth = 4, std::size_t max_entries = 1024) {
    std::size_t visited = 0;
    remove_tree_win32(path.wstring(), 0, max_depth, visited, max_entries);
}

std::int64_t filetime_to_unix_ms(const FILETIME& ft) {
    ULARGE_INTEGER uli = {};
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    // Windows epoch (1601-01-01) to Unix epoch (1970-01-01) in 100ns ticks.
    constexpr unsigned long long kEpochDiffTicks = 116444736000000000ULL;
    if (uli.QuadPart < kEpochDiffTicks) {
        return 0;
    }
    return static_cast<std::int64_t>((uli.QuadPart - kEpochDiffTicks) / 10000ULL);
}

}  // namespace

TempItemWriter::TempItemWriter(
    std::filesystem::path temp_path,
    std::filesystem::path final_path,
    std::uint64_t max_bytes)
    : temp_path_(std::move(temp_path)),
      final_path_(std::move(final_path)),
      max_bytes_(max_bytes),
      ofs_(temp_path_, std::ios::binary | std::ios::trunc) {}

TempItemWriter::~TempItemWriter() {
    if (!finished_ && !aborted_) {
        abort();
    }
}

bool TempItemWriter::is_open() const {
    return ofs_.is_open() && !aborted_;
}

bool TempItemWriter::append_chunk(std::span<const std::uint8_t> chunk, std::string& out_error) {
    if (aborted_ || finished_ || !ofs_.is_open()) {
        out_error = "Writer is not active";
        return false;
    }
    if (bytes_written_ + chunk.size() > max_bytes_) {
        abort();
        out_error = "Stream exceeded expected max_bytes";
        return false;
    }
    if (!chunk.empty()) {
        ofs_.write(reinterpret_cast<const char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
        if (!ofs_.good()) {
            abort();
            out_error = "Failed writing temp chunk";
            return false;
        }
        hasher_.update(chunk);
        bytes_written_ += chunk.size();
    }
    return true;
}

bool TempItemWriter::finish(
    std::uint64_t& out_size_bytes,
    std::string& out_sha256_hex,
    std::string& out_error) {
    if (aborted_ || finished_ || !ofs_.is_open()) {
        out_error = "Writer already finalized or aborted";
        return false;
    }
    ofs_.flush();
    if (!ofs_.good()) {
        abort();
        out_error = "Failed flushing temp file";
        return false;
    }
    ofs_.close();

    if (!MoveFileExW(
            temp_path_.c_str(),
            final_path_.c_str(),
            MOVEFILE_REPLACE_EXISTING)) {
        const DWORD err = GetLastError();
        std::error_code ec;
        std::filesystem::remove(temp_path_, ec);
        aborted_ = true;
        out_error = "MoveFileExW failed on temp item: " + std::to_string(err);
        return false;
    }

    finished_ = true;
    out_size_bytes = bytes_written_;
    out_sha256_hex = hasher_.finish_hex();
    return true;
}

void TempItemWriter::abort() {
    if (aborted_) {
        return;
    }
    aborted_ = true;
    if (ofs_.is_open()) {
        ofs_.close();
    }
    DeleteFileW(temp_path_.c_str());
    DeleteFileW(final_path_.c_str());
    // Remove parent tr_<hex> dir if it is now empty (non-recursive RemoveDirectoryW is atomic-safe with siblings).
    if (temp_path_.has_parent_path()) {
        RemoveDirectoryW(temp_path_.parent_path().c_str());
    }
}

TempTransferStorage::TempTransferStorage(std::filesystem::path base_dir)
    : base_dir_(std::move(base_dir)) {}

TempTransferStorage::~TempTransferStorage() {
    purge_all();
}

void TempTransferStorage::purge_all() {
    std::lock_guard<std::mutex> lock(mutex_);
    remove_tree_bounded(base_dir_, 4, 2048);
}

void TempTransferStorage::cleanup_transfer(std::string_view transfer_id) {
    if (!is_safe_segment(transfer_id, 128)) {
        return;
    }
    const std::filesystem::path dir = base_dir_ / canonical_transfer_dir_name(transfer_id);
    if (!is_contained_child(base_dir_, dir)) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    remove_tree_bounded(dir, 4, 1024);
}

void TempTransferStorage::purge_expired(std::int64_t max_age_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    const DWORD attrs = GetFileAttributesW(base_dir_.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) ||
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
        return;
    }
    std::wstring base = base_dir_.wstring();
    if (!base.empty() && base.back() != L'\\' && base.back() != L'/') {
        base.push_back(L'\\');
    }
    const std::wstring pattern = base + L"*";
    WIN32_FIND_DATAW ffd = {};
    FindHandleGuard fh(FindFirstFileW(pattern.c_str(), &ffd));
    if (fh.h == INVALID_HANDLE_VALUE) {
        return;
    }
    FILETIME now_ft = {};
    GetSystemTimeAsFileTime(&now_ft);
    const std::int64_t now_ms = filetime_to_unix_ms(now_ft);
    std::size_t visited = 0;
    do {
        if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) {
            continue;
        }
        if (++visited > 2048) {
            break;
        }
        if (!(ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            continue;
        }
        const std::int64_t mtime_ms = filetime_to_unix_ms(ffd.ftLastWriteTime);
        if (mtime_ms > 0 && (now_ms - mtime_ms) > max_age_ms) {
            remove_tree_bounded(base + ffd.cFileName, 4, 1024);
        }
    } while (FindNextFileW(fh.h, &ffd));
}

bool TempTransferStorage::resolve_item_path(
    std::string_view transfer_id,
    std::string_view item_id,
    std::filesystem::path& out_path,
    std::string& out_error) const {
    if (!is_safe_segment(transfer_id, 128) || !is_safe_segment(item_id, 64)) {
        out_error = "Unsafe, overlong, or reserved transfer_id/item_id";
        return false;
    }
    const auto dir = base_dir_ / canonical_transfer_dir_name(transfer_id);
    const auto candidate = dir / canonical_item_file_name(transfer_id, item_id);
    if (!is_contained_child(base_dir_, dir) || !is_contained_child(dir, candidate)) {
        out_error = "Resolved staging path failed containment validation";
        return false;
    }
    out_path = candidate;
    return true;
}

std::unique_ptr<TempItemWriter> TempTransferStorage::create_writer(
    std::string_view transfer_id,
    std::string_view item_id,
    std::uint64_t max_bytes,
    std::string& out_error) {
    std::filesystem::path final_path;
    if (!resolve_item_path(transfer_id, item_id, final_path, out_error)) {
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::error_code ec;
    std::filesystem::create_directories(final_path.parent_path(), ec);
    if (ec) {
        out_error = "Failed creating temp transfer dir: " + ec.message();
        return nullptr;
    }
    std::filesystem::path temp_path = final_path;
    temp_path += ".part";
    auto writer = std::make_unique<TempItemWriter>(temp_path, final_path, max_bytes);
    if (!writer->is_open()) {
        out_error = "Failed opening temp transfer file";
        return nullptr;
    }
    return writer;
}

bool TempTransferStorage::store_bytes_streaming(
    std::string_view transfer_id,
    std::string_view item_id,
    std::span<const std::uint8_t> bytes,
    std::uint64_t max_bytes,
    StoredTransferItem& out_item,
    std::string& out_error) {
    if (bytes.size() > max_bytes) {
        out_error = "Payload exceeds max_bytes";
        return false;
    }
    auto writer = create_writer(transfer_id, item_id, max_bytes, out_error);
    if (!writer) {
        return false;
    }
    constexpr std::size_t kChunk = clipqs::protocol::ProtocolLimits{}.streaming_chunk_bytes;
    for (std::size_t off = 0; off < bytes.size(); off += kChunk) {
        const std::size_t len = (std::min)(kChunk, bytes.size() - off);
        if (!writer->append_chunk(bytes.subspan(off, len), out_error)) {
            return false;
        }
    }
    std::uint64_t total_written = 0;
    std::string sha;
    if (!writer->finish(total_written, sha, out_error)) {
        return false;
    }
    std::filesystem::path resolved;
    resolve_item_path(transfer_id, item_id, resolved, out_error);
    out_item.transfer_id = std::string(transfer_id);
    out_item.item_id = std::string(item_id);
    out_item.file_path = std::move(resolved);
    out_item.size_bytes = total_written;
    out_item.sha256_hex = std::move(sha);
    return true;
}

bool TempTransferStorage::read_file_prefix(
    const std::filesystem::path& path,
    std::size_t max_prefix_bytes,
    std::vector<std::uint8_t>& out_prefix,
    std::uint64_t& out_total_size,
    std::string& out_error) const {
    std::error_code ec;
    out_total_size = std::filesystem::file_size(path, ec);
    if (ec) {
        out_error = "Failed stating temp file";
        return false;
    }
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        out_error = "Failed opening temp file";
        return false;
    }
    const std::size_t to_read = static_cast<std::size_t>(
        std::min<std::uint64_t>(out_total_size, static_cast<std::uint64_t>(max_prefix_bytes)));
    out_prefix.resize(to_read);
    if (to_read > 0 && !ifs.read(reinterpret_cast<char*>(out_prefix.data()), static_cast<std::streamsize>(to_read))) {
        out_error = "Failed reading temp file prefix";
        return false;
    }
    return true;
}

bool TempTransferStorage::read_file_bounded(
    const std::filesystem::path& path,
    std::uint64_t max_bytes,
    std::vector<std::uint8_t>& out_bytes,
    std::string& out_error) const {
    std::error_code ec;
    const std::uint64_t file_size = std::filesystem::file_size(path, ec);
    if (ec) {
        out_error = "Failed stating temp file";
        return false;
    }
    if (file_size > max_bytes) {
        out_error = "Temp file exceeds limit";
        return false;
    }
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        out_error = "Failed opening temp file";
        return false;
    }
    out_bytes.resize(static_cast<std::size_t>(file_size));
    if (file_size > 0 &&
        !ifs.read(reinterpret_cast<char*>(out_bytes.data()), static_cast<std::streamsize>(file_size))) {
        out_error = "Failed reading temp file";
        return false;
    }
    return true;
}

}  // namespace clipqs::clipboard
