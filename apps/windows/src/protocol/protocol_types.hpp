#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace clipqs::protocol {

inline constexpr int kProtocolVersion = 1;
inline constexpr std::uint16_t kDefaultPort = 48721;

struct ProtocolLimits {
    std::uint64_t max_control_message_bytes = 65536ULL;             // 64 KiB
    std::uint64_t inline_text_threshold_bytes = 32768ULL;           // 32 KiB
    std::uint64_t max_text_utf8_bytes = 8ULL * 1024ULL * 1024ULL;   // 8 MiB
    std::uint64_t max_image_encoded_bytes = 50ULL * 1024ULL * 1024ULL;  // 50 MiB
    std::uint32_t max_image_width = 16384U;
    std::uint32_t max_image_height = 16384U;
    std::uint64_t max_image_pixels = 64000000ULL;                   // 64 MP
    std::size_t max_items_per_transfer = 8U;
    std::uint64_t max_aggregate_payload_bytes = 100ULL * 1024ULL * 1024ULL;  // 100 MiB
    std::size_t max_concurrent_transfers = 1U;
    std::size_t streaming_chunk_bytes = 131072U;                    // 128 KiB
    std::uint64_t transfer_expiry_seconds = 120ULL;
    std::uint64_t pairing_ttl_seconds = 300ULL;
};

enum class ItemKind { Text, Image };
enum class PayloadTransport { WssInline, Https };
enum class Direction { AndroidToWindows, WindowsToAndroid };

enum class TransferState {
    Idle,
    Offered,
    Accepted,
    Transferring,
    Verifying,
    Received,
    AwaitingSelection,
    Applying,
    Completed,
    Rejected,
    Cancelled,
    Expired,
    Failed,
    IntegrityFailed
};

struct ClipboardItemMeta {
    std::string item_id;
    int order = 0;
    ItemKind kind = ItemKind::Text;
    std::string mime_type;
    std::uint64_t size_bytes = 0;
    std::string sha256;
    std::string text_encoding = "utf-8";
    PayloadTransport payload_transport = PayloadTransport::Https;
};

struct TransferOffer {
    int protocol_version = kProtocolVersion;
    std::string message_id;
    std::int64_t seq = 0;
    std::string transfer_id;
    std::string sender_device_id;
    Direction direction = Direction::AndroidToWindows;
    std::int64_t created_at_ms = 0;
    std::string transfer_token;  // Optional: present on WindowsToAndroid HTTPS offers
    std::int64_t expires_at_ms = 0;
    std::vector<ClipboardItemMeta> items;
};

struct DeviceHello {
    int protocol_version = kProtocolVersion;
    std::string message_id;
    std::int64_t seq = 0;
    std::string device_id;
    std::string device_name;
    int min_supported_version = kProtocolVersion;
    int max_supported_version = kProtocolVersion;
    std::string client_nonce;
};

struct QrPairingPayload {
    int v = kProtocolVersion;
    std::string service = "clipqs";
    std::string server_id;
    std::string server_name;
    std::string server_host;
    std::vector<std::string> endpoints;
    std::uint16_t port = kDefaultPort;
    std::string cert_sha256;
    std::string spki_sha256;
    std::string pairing_token;
    std::int64_t expires_at_ms = 0;
};

struct TransferProgress {
    int protocol_version = kProtocolVersion;
    std::string message_id;
    std::int64_t seq = 0;
    std::string transfer_id;
    int completed_items = 0;
    int total_items = 0;
    std::int64_t bytes_transferred = 0;
    std::int64_t total_bytes = 0;
};

struct ParseResult {
    bool ok = false;
    std::string error_code;
    std::string error_message;
};

inline std::string transfer_state_to_string(TransferState state) {
    switch (state) {
        case TransferState::Idle: return "IDLE";
        case TransferState::Offered: return "OFFERED";
        case TransferState::Accepted: return "ACCEPTED";
        case TransferState::Transferring: return "TRANSFERRING";
        case TransferState::Verifying: return "VERIFYING";
        case TransferState::Received: return "RECEIVED";
        case TransferState::AwaitingSelection: return "AWAITING_SELECTION";
        case TransferState::Applying: return "APPLYING";
        case TransferState::Completed: return "COMPLETED";
        case TransferState::Rejected: return "REJECTED";
        case TransferState::Cancelled: return "CANCELLED";
        case TransferState::Expired: return "EXPIRED";
        case TransferState::Failed: return "FAILED";
        case TransferState::IntegrityFailed: return "INTEGRITY_FAILED";
    }
    return "FAILED";
}

inline std::string direction_to_string(Direction d) {
    return d == Direction::AndroidToWindows ? "android_to_windows" : "windows_to_android";
}

}  // namespace clipqs::protocol
