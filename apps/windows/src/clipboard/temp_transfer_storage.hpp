#pragma once

#include "security/crypto_win.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace clipqs::clipboard {

struct StoredTransferItem {
    std::string transfer_id;
    std::string item_id;
    std::filesystem::path file_path;
    std::uint64_t size_bytes = 0;
    std::string sha256_hex;
    std::int64_t created_at_ms = 0;
};

class TempItemWriter {
public:
    TempItemWriter(
        std::filesystem::path temp_path,
        std::filesystem::path final_path,
        std::uint64_t max_bytes);
    ~TempItemWriter();

    TempItemWriter(const TempItemWriter&) = delete;
    TempItemWriter& operator=(const TempItemWriter&) = delete;

    bool is_open() const;
    bool append_chunk(std::span<const std::uint8_t> chunk, std::string& out_error);
    bool finish(
        std::uint64_t& out_size_bytes,
        std::string& out_sha256_hex,
        std::string& out_error);
    void abort();

    std::uint64_t bytes_written() const { return bytes_written_; }

private:
    std::filesystem::path temp_path_;
    std::filesystem::path final_path_;
    std::uint64_t max_bytes_ = 0;
    std::uint64_t bytes_written_ = 0;
    std::ofstream ofs_;
    clipqs::security::IncrementalSha256 hasher_;
    bool finished_ = false;
    bool aborted_ = false;
};

class TempTransferStorage {
public:
    explicit TempTransferStorage(std::filesystem::path base_dir);
    ~TempTransferStorage();

    TempTransferStorage(const TempTransferStorage&) = delete;
    TempTransferStorage& operator=(const TempTransferStorage&) = delete;

    const std::filesystem::path& base_dir() const { return base_dir_; }

    // Deletes all directories under temp_transfers/ from previous runs.
    void purge_all();

    // Deletes a specific transfer's directory and temporary files.
    void cleanup_transfer(std::string_view transfer_id);

    // Deletes transfer directories older than max_age_ms.
    void purge_expired(std::int64_t max_age_ms);

    // Opens a streaming 128 KiB-chunk writer that incrementally computes SHA-256.
    std::unique_ptr<TempItemWriter> create_writer(
        std::string_view transfer_id,
        std::string_view item_id,
        std::uint64_t max_bytes,
        std::string& out_error);

    // Streams an in-memory buffer into storage in 128 KiB chunks (used for Windows -> Android GET source staging).
    bool store_bytes_streaming(
        std::string_view transfer_id,
        std::string_view item_id,
        std::span<const std::uint8_t> bytes,
        std::uint64_t max_bytes,
        StoredTransferItem& out_item,
        std::string& out_error);

    // Resolves validated item path inside base_dir_/transferId/itemId.bin (prevents traversal).
    bool resolve_item_path(
        std::string_view transfer_id,
        std::string_view item_id,
        std::filesystem::path& out_path,
        std::string& out_error) const;

    // Reads item header bytes without loading entire payload into RAM.
    bool read_file_prefix(
        const std::filesystem::path& path,
        std::size_t max_prefix_bytes,
        std::vector<std::uint8_t>& out_prefix,
        std::uint64_t& out_total_size,
        std::string& out_error) const;

    // Reads bounded file bytes after verification / size checks.
    bool read_file_bounded(
        const std::filesystem::path& path,
        std::uint64_t max_bytes,
        std::vector<std::uint8_t>& out_bytes,
        std::string& out_error) const;

private:
    std::filesystem::path base_dir_;
    mutable std::mutex mutex_;
};

}  // namespace clipqs::clipboard
