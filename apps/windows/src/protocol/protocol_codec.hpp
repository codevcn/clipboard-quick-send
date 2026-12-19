#pragma once

#include "protocol/protocol_types.hpp"

#include <nlohmann/json.hpp>

#include <string>
#include <string_view>

namespace clipqs::protocol {

bool is_valid_sha256_hex(std::string_view hex);
bool is_supported_mime(ItemKind kind, std::string_view mime);
bool is_valid_identifier(std::string_view id, std::size_t max_len = 128);
bool is_supported_message_type(std::string_view type);
bool try_extract_int32(const nlohmann::json& v, int& out);
bool try_extract_int64(const nlohmann::json& v, std::int64_t& out);
bool parse_strict_json_object(std::string_view raw_json, nlohmann::json& out_json, std::string& out_error);

// Builds exact canonical auth transcript per SPEC.md §3.2.
std::string build_auth_transcript(
    std::string_view session_id,
    std::string_view server_nonce,
    std::string_view client_nonce,
    std::string_view device_id,
    std::string_view server_id);

ParseResult parse_envelope_json(
    std::string_view raw_json,
    std::size_t max_bytes,
    nlohmann::json& out_json,
    std::string& out_type,
    std::string& out_message_id,
    std::int64_t& out_seq);

ParseResult parse_device_hello(const nlohmann::json& j, DeviceHello& out);
ParseResult parse_transfer_offer(
    const nlohmann::json& j,
    const ProtocolLimits& limits,
    TransferOffer& out);
ParseResult parse_transfer_progress(
    const nlohmann::json& j,
    const ProtocolLimits& limits,
    TransferProgress& out);

nlohmann::json make_device_challenge(
    std::string_view message_id,
    std::int64_t seq,
    std::string_view session_id,
    std::string_view server_id,
    std::string_view server_nonce,
    int negotiated_version = kProtocolVersion);

nlohmann::json make_device_ready(
    std::string_view message_id,
    std::int64_t seq,
    std::string_view session_id,
    std::string_view server_id,
    std::string_view server_name,
    const ProtocolLimits& limits);

nlohmann::json make_transfer_offer_json(const TransferOffer& offer);

nlohmann::json make_transfer_accept(
    std::string_view message_id,
    std::int64_t seq,
    std::string_view transfer_id,
    std::string_view transfer_token,
    std::int64_t expires_at_ms);

nlohmann::json make_transfer_text(
    std::string_view message_id,
    std::int64_t seq,
    std::string_view transfer_id,
    std::string_view item_id,
    std::string_view text_utf8);

nlohmann::json make_transfer_progress(
    std::string_view message_id,
    std::int64_t seq,
    std::string_view transfer_id,
    int completed_items,
    int total_items,
    std::int64_t bytes_transferred,
    std::int64_t total_bytes);

nlohmann::json make_transfer_status(
    std::string_view message_id,
    std::int64_t seq,
    std::string_view transfer_id,
    TransferState state,
    std::string_view error_code = {},
    std::string_view error_message = {},
    std::string_view applied_item_id = {});

nlohmann::json make_transfer_cancel(
    std::string_view message_id,
    std::int64_t seq,
    std::string_view transfer_id,
    std::string_view reason = {});

nlohmann::json make_error_message(
    std::string_view message_id,
    std::int64_t seq,
    std::string_view error_code,
    std::string_view error_message,
    std::string_view transfer_id = {});

nlohmann::json make_qr_pairing_json(const QrPairingPayload& qr);

}  // namespace clipqs::protocol
