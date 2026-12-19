#include "protocol/protocol_codec.hpp"

#include <algorithm>
#include <cctype>
#include <limits>
#include <set>
#include <unordered_set>
#include <vector>

namespace clipqs::protocol {
namespace {

class NoDuplicateKeySax : public nlohmann::json_sax<nlohmann::json> {
public:
    bool duplicate_found = false;

    bool null() override { return true; }
    bool boolean(bool) override { return true; }
    bool number_integer(number_integer_t) override { return true; }
    bool number_unsigned(number_unsigned_t) override { return true; }
    bool number_float(number_float_t, const string_t&) override { return true; }
    bool string(string_t&) override { return true; }
    bool binary(binary_t&) override { return true; }
    bool start_object(std::size_t) override {
        key_scopes_.emplace_back();
        return true;
    }
    bool key(string_t& val) override {
        if (key_scopes_.empty() || !key_scopes_.back().insert(val).second) {
            duplicate_found = true;
            return false;
        }
        return true;
    }
    bool end_object() override {
        if (!key_scopes_.empty()) key_scopes_.pop_back();
        return true;
    }
    bool start_array(std::size_t) override { return true; }
    bool end_array() override { return true; }
    bool parse_error(std::size_t, const std::string&, const nlohmann::detail::exception&) override {
        return false;
    }

private:
    std::vector<std::unordered_set<std::string>> key_scopes_;
};

template <typename IntT>
bool extract_exact_int(const nlohmann::json& v, IntT& out) {
    if (!v.is_number_integer()) return false;
    if (v.is_number_unsigned()) {
        const auto u = v.get<std::uint64_t>();
        if (u > static_cast<std::uint64_t>(std::numeric_limits<IntT>::max())) {
            return false;
        }
        out = static_cast<IntT>(u);
        return true;
    }
    const auto s = v.get<std::int64_t>();
    if (s < static_cast<std::int64_t>(std::numeric_limits<IntT>::min()) ||
        s > static_cast<std::int64_t>(std::numeric_limits<IntT>::max())) {
        return false;
    }
    out = static_cast<IntT>(s);
    return true;
}

bool get_required_string(const nlohmann::json& j, const char* key, std::string& out) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_string()) return false;
    out = it->get<std::string>();
    return !out.empty();
}

bool get_optional_string(const nlohmann::json& j, const char* key, std::string& out) {
    auto it = j.find(key);
    if (it == j.end() || it->is_null()) return true;
    if (!it->is_string()) return false;
    out = it->get<std::string>();
    return true;
}

template <typename IntT>
bool get_required_int(const nlohmann::json& j, const char* key, IntT& out) {
    auto it = j.find(key);
    if (it == j.end()) return false;
    return extract_exact_int(*it, out);
}

template <typename IntT>
bool get_optional_int(const nlohmann::json& j, const char* key, IntT& out) {
    auto it = j.find(key);
    if (it == j.end() || it->is_null()) return true;
    return extract_exact_int(*it, out);
}

}  // namespace

bool try_extract_int32(const nlohmann::json& v, int& out) {
    return extract_exact_int<int>(v, out);
}

bool try_extract_int64(const nlohmann::json& v, std::int64_t& out) {
    return extract_exact_int<std::int64_t>(v, out);
}

bool parse_strict_json_object(std::string_view raw_json, nlohmann::json& out_json, std::string& out_error) {
    NoDuplicateKeySax sax;
    const bool sax_ok = nlohmann::json::sax_parse(raw_json, &sax);
    if (sax.duplicate_found) {
        out_error = "Duplicate JSON key rejected";
        return false;
    }
    if (!sax_ok) {
        out_error = "Invalid JSON syntax";
        return false;
    }
    nlohmann::json parsed = nlohmann::json::parse(raw_json, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
        out_error = "Invalid JSON object";
        return false;
    }
    out_json = std::move(parsed);
    return true;
}

bool is_supported_message_type(std::string_view type) {
    static const char* const kSupported[] = {
        "device.hello",
        "device.challenge",
        "device.auth",
        "device.ready",
        "transfer.offer",
        "transfer.accept",
        "transfer.text",
        "transfer.progress",
        "transfer.status",
        "transfer.cancel",
        "error",
        "ping",
        "pong"
    };
    for (const char* allowed : kSupported) {
        if (type == allowed) return true;
    }
    return false;
}

bool is_valid_sha256_hex(std::string_view hex) {
    if (hex.size() != 64) return false;
    for (unsigned char c : hex) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

bool is_supported_mime(ItemKind kind, std::string_view mime) {
    if (kind == ItemKind::Text) {
        return mime == "text/plain";
    }
    return mime == "image/png" || mime == "image/jpeg" || mime == "image/webp";
}

bool is_valid_identifier(std::string_view id, std::size_t max_len) {
    if (id.empty() || id.size() > max_len) return false;
    for (unsigned char c : id) {
        const bool ok = std::isalnum(c) || c == '-' || c == '_';
        if (!ok) return false;
    }
    return true;
}

std::string build_auth_transcript(
    std::string_view session_id,
    std::string_view server_nonce,
    std::string_view client_nonce,
    std::string_view device_id,
    std::string_view server_id) {
    std::string out;
    out.reserve(16 + session_id.size() + server_nonce.size() + client_nonce.size() +
                device_id.size() + server_id.size() + 8);
    out.append("clipqs-v1-auth|");
    out.append(session_id);
    out.push_back('|');
    out.append(server_nonce);
    out.push_back('|');
    out.append(client_nonce);
    out.push_back('|');
    out.append(device_id);
    out.push_back('|');
    out.append(server_id);
    return out;
}

ParseResult parse_envelope_json(
    std::string_view raw_json,
    std::size_t max_bytes,
    nlohmann::json& out_json,
    std::string& out_type,
    std::string& out_message_id,
    std::int64_t& out_seq) {
    if (raw_json.size() > max_bytes) {
        return {false, "ERR_PAYLOAD_TOO_LARGE", "Control message exceeds limit"};
    }
    nlohmann::json parsed;
    std::string json_err;
    if (!parse_strict_json_object(raw_json, parsed, json_err)) {
        return {false, "ERR_MALFORMED_MESSAGE", json_err};
    }

    auto ver_it = parsed.find("protocolVersion");
    if (ver_it == parsed.end() || !ver_it->is_number_integer()) {
        return {false, "ERR_MALFORMED_MESSAGE", "Missing protocolVersion"};
    }
    int ver = 0;
    if (!extract_exact_int<int>(*ver_it, ver)) {
        return {false, "ERR_MALFORMED_MESSAGE", "protocolVersion integer overflow"};
    }
    if (ver != kProtocolVersion) {
        return {false, "ERR_UNSUPPORTED_VERSION", "Unsupported protocolVersion"};
    }

    if (!get_required_string(parsed, "type", out_type) ||
        !is_supported_message_type(out_type) ||
        !get_required_string(parsed, "messageId", out_message_id) ||
        !is_valid_identifier(out_message_id, 128)) {
        return {false, "ERR_MALFORMED_MESSAGE", "Invalid or unsupported type or messageId"};
    }

    auto seq_it = parsed.find("seq");
    if (seq_it == parsed.end() || !seq_it->is_number_integer()) {
        return {false, "ERR_MALFORMED_MESSAGE", "Missing integer seq"};
    }
    if (!extract_exact_int<std::int64_t>(*seq_it, out_seq) || out_seq < 1) {
        return {false, "ERR_MALFORMED_MESSAGE", "seq must be >= 1 and fit signed int64"};
    }

    out_json = std::move(parsed);
    return {true, {}, {}};
}

ParseResult parse_device_hello(const nlohmann::json& j, DeviceHello& out) {
    out = {};
    if (!get_required_int(j, "protocolVersion", out.protocol_version) ||
        !get_required_int(j, "seq", out.seq) ||
        !get_required_string(j, "messageId", out.message_id) ||
        !get_required_string(j, "deviceId", out.device_id) ||
        !is_valid_identifier(out.device_id, 128) ||
        !get_required_string(j, "deviceName", out.device_name) ||
        !get_required_string(j, "clientNonce", out.client_nonce)) {
        return {false, "ERR_MALFORMED_MESSAGE", "Invalid device.hello fields"};
    }
    out.min_supported_version = kProtocolVersion;
    out.max_supported_version = kProtocolVersion;
    if (!get_optional_int(j, "minSupportedVersion", out.min_supported_version) ||
        !get_optional_int(j, "maxSupportedVersion", out.max_supported_version) ||
        out.min_supported_version < 1 || out.max_supported_version < out.min_supported_version) {
        return {false, "ERR_MALFORMED_MESSAGE", "Invalid version range in device.hello"};
    }
    if (out.min_supported_version > kProtocolVersion || out.max_supported_version < kProtocolVersion) {
        return {false, "ERR_UNSUPPORTED_VERSION", "No overlapping protocol version"};
    }
    if (out.device_name.size() > 128 || out.client_nonce.size() > 128) {
        return {false, "ERR_MALFORMED_MESSAGE", "device.hello field length out of bounds"};
    }
    return {true, {}, {}};
}

ParseResult parse_transfer_offer(
    const nlohmann::json& j,
    const ProtocolLimits& limits,
    TransferOffer& out) {
    out = {};
    if (!get_required_int(j, "protocolVersion", out.protocol_version) ||
        !get_required_int(j, "seq", out.seq) ||
        !get_required_string(j, "messageId", out.message_id) ||
        !get_required_string(j, "transferId", out.transfer_id) ||
        !is_valid_identifier(out.transfer_id, 128) ||
        !get_required_string(j, "senderDeviceId", out.sender_device_id) ||
        !is_valid_identifier(out.sender_device_id, 128)) {
        return {false, "ERR_MALFORMED_MESSAGE", "Invalid transfer.offer identifiers"};
    }

    std::string dir_str;
    if (!get_required_string(j, "direction", dir_str)) {
        return {false, "ERR_MALFORMED_MESSAGE", "Missing direction"};
    }
    if (dir_str == "android_to_windows") {
        out.direction = Direction::AndroidToWindows;
    } else if (dir_str == "windows_to_android") {
        out.direction = Direction::WindowsToAndroid;
    } else {
        return {false, "ERR_MALFORMED_MESSAGE", "Invalid direction"};
    }

    if (!get_required_int(j, "createdAtMs", out.created_at_ms) || out.created_at_ms <= 0) {
        return {false, "ERR_MALFORMED_MESSAGE", "Invalid createdAtMs"};
    }
    if (!get_optional_string(j, "transferToken", out.transfer_token) ||
        !get_optional_int(j, "expiresAtMs", out.expires_at_ms)) {
        return {false, "ERR_MALFORMED_MESSAGE", "Invalid token/expiry field types"};
    }
    if (j.contains("expiresAtMs") && !j["expiresAtMs"].is_null() && out.expires_at_ms <= 0) {
        return {false, "ERR_MALFORMED_MESSAGE", "expiresAtMs must be >= 1"};
    }
    if (!out.transfer_token.empty() && (out.transfer_token.size() > 256 || out.expires_at_ms <= 0)) {
        return {false, "ERR_MALFORMED_MESSAGE", "transferToken requires valid length and expiresAtMs"};
    }
    if (j.contains("transferToken") && !j["transferToken"].is_null() && out.transfer_token.empty()) {
        return {false, "ERR_MALFORMED_MESSAGE", "transferToken cannot be empty"};
    }

    auto items_it = j.find("items");
    if (items_it == j.end() || !items_it->is_array() || items_it->empty()) {
        return {false, "ERR_MALFORMED_MESSAGE", "items must be a non-empty array"};
    }
    if (items_it->size() > limits.max_items_per_transfer) {
        return {false, "ERR_PAYLOAD_TOO_LARGE", "Item count exceeds maxItemsPerTransfer"};
    }

    std::uint64_t total_bytes = 0;
    std::set<std::string> seen_ids;
    std::set<int> seen_orders;
    for (const auto& item_j : *items_it) {
        if (!item_j.is_object()) {
            return {false, "ERR_MALFORMED_MESSAGE", "Item must be an object"};
        }
        ClipboardItemMeta item;
        if (!get_required_string(item_j, "itemId", item.item_id) ||
            !is_valid_identifier(item.item_id, 64) ||
            !seen_ids.insert(item.item_id).second) {
            return {false, "ERR_MALFORMED_MESSAGE", "Invalid or duplicate itemId"};
        }
        if (!get_required_int(item_j, "order", item.order) ||
            item.order < 0 ||
            static_cast<std::size_t>(item.order) >= items_it->size() ||
            !seen_orders.insert(item.order).second) {
            return {false, "ERR_MALFORMED_MESSAGE", "Item order must be unique and contiguous in 0..items.size-1"};
        }

        std::string kind_str;
        if (!get_required_string(item_j, "kind", kind_str)) {
            return {false, "ERR_MALFORMED_MESSAGE", "Missing item kind"};
        }
        if (kind_str == "text") {
            item.kind = ItemKind::Text;
        } else if (kind_str == "image") {
            item.kind = ItemKind::Image;
        } else {
            return {false, "ERR_UNSUPPORTED_MIME", "Unsupported item kind"};
        }

        if (!get_required_string(item_j, "mimeType", item.mime_type)) {
            return {false, "ERR_MALFORMED_MESSAGE", "Missing mimeType"};
        }
        if (!is_supported_mime(item.kind, item.mime_type)) {
            return {false, "ERR_UNSUPPORTED_MIME", "Unsupported MIME type: " + item.mime_type};
        }

        if (!item_j.contains("sizeBytes") || !item_j["sizeBytes"].is_number_unsigned()) {
            return {false, "ERR_MALFORMED_MESSAGE", "Invalid sizeBytes"};
        }
        item.size_bytes = item_j["sizeBytes"].get<std::uint64_t>();
        if (item.size_bytes == 0) {
            return {false, "ERR_MALFORMED_MESSAGE", "sizeBytes must be > 0"};
        }
        if (item.kind == ItemKind::Text && item.size_bytes > limits.max_text_utf8_bytes) {
            return {false, "ERR_PAYLOAD_TOO_LARGE", "Text item exceeds maxTextUtf8Bytes"};
        }
        if (item.kind == ItemKind::Image && item.size_bytes > limits.max_image_encoded_bytes) {
            return {false, "ERR_PAYLOAD_TOO_LARGE", "Image item exceeds maxImageEncodedBytes"};
        }
        if (total_bytes > limits.max_aggregate_payload_bytes - item.size_bytes) {
            return {false, "ERR_PAYLOAD_TOO_LARGE", "Aggregate payload exceeds maxAggregatePayloadBytes"};
        }
        total_bytes += item.size_bytes;

        if (!get_required_string(item_j, "sha256", item.sha256) || !is_valid_sha256_hex(item.sha256)) {
            return {false, "ERR_MALFORMED_MESSAGE", "Invalid sha256 digest"};
        }

        if (item.kind == ItemKind::Text) {
            item.text_encoding = "utf-8";
            if (!get_optional_string(item_j, "textEncoding", item.text_encoding) ||
                item.text_encoding != "utf-8") {
                return {false, "ERR_MALFORMED_MESSAGE", "Unsupported textEncoding"};
            }
        }

        std::string transport_str;
        if (!get_required_string(item_j, "payloadTransport", transport_str)) {
            return {false, "ERR_MALFORMED_MESSAGE", "Missing payloadTransport"};
        }
        if (transport_str == "wss_inline") {
            if (item.kind != ItemKind::Text || item.size_bytes > limits.inline_text_threshold_bytes ||
                items_it->size() > 1) {
                return {false, "ERR_PAYLOAD_TOO_LARGE", "wss_inline only allowed for single small text item"};
            }
            item.payload_transport = PayloadTransport::WssInline;
        } else if (transport_str == "https") {
            item.payload_transport = PayloadTransport::Https;
        } else {
            return {false, "ERR_MALFORMED_MESSAGE", "Unsupported payloadTransport"};
        }

        out.items.push_back(std::move(item));
    }

    std::sort(out.items.begin(), out.items.end(), [](const ClipboardItemMeta& a, const ClipboardItemMeta& b) {
        return a.order < b.order;
    });
    if (out.direction == Direction::WindowsToAndroid) {
        const bool has_https = std::any_of(out.items.begin(), out.items.end(), [](const ClipboardItemMeta& it) {
            return it.payload_transport == PayloadTransport::Https;
        });
        if (has_https && (out.transfer_token.empty() || out.expires_at_ms <= 0)) {
            return {false, "ERR_MALFORMED_MESSAGE", "windows_to_android HTTPS offer requires transferToken and expiresAtMs"};
        }
    }
    return {true, {}, {}};
}

ParseResult parse_transfer_progress(
    const nlohmann::json& j,
    const ProtocolLimits& limits,
    TransferProgress& out) {
    out = {};
    if (!get_required_int(j, "protocolVersion", out.protocol_version) ||
        out.protocol_version != kProtocolVersion ||
        !get_required_int(j, "seq", out.seq) ||
        out.seq < 1 ||
        !get_required_string(j, "messageId", out.message_id) ||
        !is_valid_identifier(out.message_id, 128) ||
        !get_required_string(j, "transferId", out.transfer_id) ||
        !is_valid_identifier(out.transfer_id, 128) ||
        !get_required_int(j, "completedItems", out.completed_items) ||
        !get_required_int(j, "totalItems", out.total_items) ||
        !get_required_int(j, "bytesTransferred", out.bytes_transferred) ||
        !get_required_int(j, "totalBytes", out.total_bytes)) {
        return {false, "ERR_MALFORMED_MESSAGE", "Invalid transfer.progress fields"};
    }
    if (out.total_items < 1 ||
        static_cast<std::size_t>(out.total_items) > limits.max_items_per_transfer ||
        out.completed_items < 0 ||
        out.completed_items > out.total_items ||
        out.total_bytes < 1 ||
        static_cast<std::uint64_t>(out.total_bytes) > limits.max_aggregate_payload_bytes ||
        out.bytes_transferred < 0 ||
        out.bytes_transferred > out.total_bytes) {
        return {false, "ERR_MALFORMED_MESSAGE", "Out-of-range transfer.progress counters"};
    }
    return {true, {}, {}};
}

nlohmann::json make_device_challenge(
    std::string_view message_id,
    std::int64_t seq,
    std::string_view session_id,
    std::string_view server_id,
    std::string_view server_nonce,
    int negotiated_version) {
    return {
        {"protocolVersion", kProtocolVersion},
        {"type", "device.challenge"},
        {"messageId", message_id},
        {"seq", seq},
        {"sessionId", session_id},
        {"serverId", server_id},
        {"serverNonce", server_nonce},
        {"negotiatedVersion", negotiated_version}
    };
}

nlohmann::json make_device_ready(
    std::string_view message_id,
    std::int64_t seq,
    std::string_view session_id,
    std::string_view server_id,
    std::string_view server_name,
    const ProtocolLimits& limits) {
    return {
        {"protocolVersion", kProtocolVersion},
        {"type", "device.ready"},
        {"messageId", message_id},
        {"seq", seq},
        {"sessionId", session_id},
        {"serverId", server_id},
        {"serverName", server_name},
        {"limits", {
            {"maxControlMessageBytes", limits.max_control_message_bytes},
            {"inlineTextThresholdBytes", limits.inline_text_threshold_bytes},
            {"maxTextUtf8Bytes", limits.max_text_utf8_bytes},
            {"maxImageEncodedBytes", limits.max_image_encoded_bytes},
            {"maxImageWidth", limits.max_image_width},
            {"maxImageHeight", limits.max_image_height},
            {"maxImagePixels", limits.max_image_pixels},
            {"maxItemsPerTransfer", limits.max_items_per_transfer},
            {"maxAggregatePayloadBytes", limits.max_aggregate_payload_bytes},
            {"maxConcurrentTransfers", limits.max_concurrent_transfers}
        }}
    };
}

nlohmann::json make_transfer_offer_json(const TransferOffer& offer) {
    nlohmann::json items_j = nlohmann::json::array();
    for (const auto& item : offer.items) {
        nlohmann::json it{
            {"itemId", item.item_id},
            {"order", item.order},
            {"kind", item.kind == ItemKind::Text ? "text" : "image"},
            {"mimeType", item.mime_type},
            {"sizeBytes", item.size_bytes},
            {"sha256", item.sha256},
            {"payloadTransport", item.payload_transport == PayloadTransport::WssInline ? "wss_inline" : "https"}
        };
        if (item.kind == ItemKind::Text) {
            it["textEncoding"] = item.text_encoding;
        }
        items_j.push_back(std::move(it));
    }
    nlohmann::json j{
        {"protocolVersion", offer.protocol_version},
        {"type", "transfer.offer"},
        {"messageId", offer.message_id},
        {"seq", offer.seq},
        {"transferId", offer.transfer_id},
        {"senderDeviceId", offer.sender_device_id},
        {"direction", direction_to_string(offer.direction)},
        {"createdAtMs", offer.created_at_ms},
        {"items", std::move(items_j)}
    };
    if (!offer.transfer_token.empty()) {
        j["transferToken"] = offer.transfer_token;
    }
    if (offer.expires_at_ms > 0) {
        j["expiresAtMs"] = offer.expires_at_ms;
    }
    return j;
}

nlohmann::json make_transfer_accept(
    std::string_view message_id,
    std::int64_t seq,
    std::string_view transfer_id,
    std::string_view transfer_token,
    std::int64_t expires_at_ms) {
    return {
        {"protocolVersion", kProtocolVersion},
        {"type", "transfer.accept"},
        {"messageId", message_id},
        {"seq", seq},
        {"transferId", transfer_id},
        {"transferToken", transfer_token},
        {"expiresAtMs", expires_at_ms}
    };
}

nlohmann::json make_transfer_text(
    std::string_view message_id,
    std::int64_t seq,
    std::string_view transfer_id,
    std::string_view item_id,
    std::string_view text_utf8) {
    return {
        {"protocolVersion", kProtocolVersion},
        {"type", "transfer.text"},
        {"messageId", message_id},
        {"seq", seq},
        {"transferId", transfer_id},
        {"itemId", item_id},
        {"text", text_utf8}
    };
}

nlohmann::json make_transfer_progress(
    std::string_view message_id,
    std::int64_t seq,
    std::string_view transfer_id,
    int completed_items,
    int total_items,
    std::int64_t bytes_transferred,
    std::int64_t total_bytes) {
    return {
        {"protocolVersion", kProtocolVersion},
        {"type", "transfer.progress"},
        {"messageId", message_id},
        {"seq", seq},
        {"transferId", transfer_id},
        {"completedItems", completed_items},
        {"totalItems", total_items},
        {"bytesTransferred", bytes_transferred},
        {"totalBytes", total_bytes}
    };
}

nlohmann::json make_transfer_status(
    std::string_view message_id,
    std::int64_t seq,
    std::string_view transfer_id,
    TransferState state,
    std::string_view error_code,
    std::string_view error_message,
    std::string_view applied_item_id) {
    nlohmann::json j{
        {"protocolVersion", kProtocolVersion},
        {"type", "transfer.status"},
        {"messageId", message_id},
        {"seq", seq},
        {"transferId", transfer_id},
        {"state", transfer_state_to_string(state)}
    };
    if (!applied_item_id.empty()) j["appliedItemId"] = applied_item_id;
    if (!error_code.empty()) j["errorCode"] = error_code;
    if (!error_message.empty()) j["errorMessage"] = error_message;
    return j;
}

nlohmann::json make_transfer_cancel(
    std::string_view message_id,
    std::int64_t seq,
    std::string_view transfer_id,
    std::string_view reason) {
    nlohmann::json j{
        {"protocolVersion", kProtocolVersion},
        {"type", "transfer.cancel"},
        {"messageId", message_id},
        {"seq", seq},
        {"transferId", transfer_id}
    };
    if (!reason.empty()) j["reason"] = reason;
    return j;
}

nlohmann::json make_error_message(
    std::string_view message_id,
    std::int64_t seq,
    std::string_view error_code,
    std::string_view error_message,
    std::string_view transfer_id) {
    nlohmann::json j{
        {"protocolVersion", kProtocolVersion},
        {"type", "error"},
        {"messageId", message_id},
        {"seq", seq},
        {"errorCode", error_code},
        {"errorMessage", error_message}
    };
    if (!transfer_id.empty()) j["transferId"] = transfer_id;
    return j;
}

nlohmann::json make_qr_pairing_json(const QrPairingPayload& qr) {
    return {
        {"v", qr.v},
        {"service", qr.service},
        {"serverId", qr.server_id},
        {"serverName", qr.server_name},
        {"serverHost", qr.server_host},
        {"endpoints", qr.endpoints},
        {"port", qr.port},
        {"certSha256", qr.cert_sha256},
        {"spkiSha256", qr.spki_sha256},
        {"pairingToken", qr.pairing_token},
        {"expiresAtMs", qr.expires_at_ms}
    };
}

}  // namespace clipqs::protocol
