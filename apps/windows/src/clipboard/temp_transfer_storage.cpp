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
    std::error_code ec;
    std::filesystem::remove(temp_path_, ec);
    std::filesystem::remove(final_path_, ec);
    // Remove parent tr_<hex> dir if it is now empty (non-recursive remove is atomic-safe with siblings).
    if (temp_path_.has_parent_path()) {
        std::filesystem::remove(temp_path_.parent_path(), ec);
    }
}

TempTransferStorage::TempTransferStorage(std::filesystem::path base_dir)
    : base_dir_(std::move(base_dir)) {}

TempTransferStorage::~TempTransferStorage() {
    purge_all();
}

void TempTransferStorage::purge_all() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::error_code ec;
    if (std::filesystem::exists(base_dir_, ec)) {
        std::filesystem::remove_all(base_dir_, ec);
    }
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
    std::error_code ec;
    if (std::filesystem::exists(dir, ec)) {
        std::filesystem::remove_all(dir, ec);
    }
}

void TempTransferStorage::purge_expired(std::int64_t max_age_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::error_code ec;
    if (!std::filesystem::exists(base_dir_, ec)) {
        return;
    }
    const auto now = std::filesystem::file_time_type::clock::now();
    for (const auto& entry : std::filesystem::directory_iterator(base_dir_, ec)) {
        if (!entry.is_directory(ec)) {
            continue;
        }
        const auto mtime = entry.last_write_time(ec);
        if (ec) {
            continue;
        }
        const auto age_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - mtime).count();
        if (age_ms > max_age_ms) {
            std::filesystem::remove_all(entry.path(), ec);
        }
    }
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
