#pragma once

#include "clipboard/clipboard_bridge.hpp"
#include "clipboard/temp_transfer_storage.hpp"
#include "protocol/protocol_types.hpp"
#include "security/trust_store.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace clipqs::transfer {

struct PeerSessionInfo {
    std::string session_id;
    std::string device_id;
    std::string device_name;
    bool authenticated = false;
    std::int64_t connected_at_ms = 0;
};

struct TransferItemSnapshot {
    std::string item_id;
    int order = 0;
    clipqs::protocol::ItemKind kind = clipqs::protocol::ItemKind::Text;
    std::string mime_type;
    std::uint64_t size_bytes = 0;
    std::string sha256;
    clipqs::protocol::PayloadTransport transport = clipqs::protocol::PayloadTransport::Https;
    bool received = false;
    bool verified = false;
    std::string text_preview_redacted;  // Safe metadata only e.g. "Text (142 bytes)" — no sensitive text in logs
    std::filesystem::path staged_file_path;
};

struct TransferSnapshot {
    std::string transfer_id;
    std::string device_id;
    std::string device_name;
    clipqs::protocol::Direction direction = clipqs::protocol::Direction::AndroidToWindows;
    clipqs::protocol::TransferState state = clipqs::protocol::TransferState::Idle;
    std::string error_code;
    std::string error_message;
    std::string applied_item_id;
    std::int64_t created_at_ms = 0;
    std::int64_t expires_at_ms = 0;
    std::uint64_t bytes_transferred = 0;
    std::uint64_t total_bytes = 0;
    std::vector<TransferItemSnapshot> items;
};

struct AuditLogEntry {
    std::int64_t timestamp_ms = 0;
    std::string component;
    std::string event;
    std::string transfer_id;
    std::string device_id;
    std::string state;
    std::string error_code;
    std::string mime_type;
    std::uint64_t size_bytes = 0;
};

// Transport hook used by coordinator to push outbound WSS JSON frames or close a socket.
struct SessionOutboundSink {
    std::function<void(std::string_view json_text)> send_text;
    std::function<void(std::string_view reason)> close_socket;
};

using AbortTransferStreamsCallback = std::function<void(std::string_view transfer_id)>;
using AbortDeviceStreamsCallback = std::function<void(std::string_view device_id)>;

struct UiEventCallbacks {
    std::function<void(std::optional<PeerSessionInfo> connected_peer)> on_peer_changed;
    std::function<void(const TransferSnapshot& snapshot)> on_transfer_updated;
    std::function<void(const TransferSnapshot& snapshot)> on_selection_required;
    std::function<void(const AuditLogEntry& entry)> on_audit_log;
};

struct HttpsUploadHandle {
    bool ok = false;
    int http_status = 403;
    std::string error_code;
    std::string error_message;
    std::string transfer_id;
    std::string item_id;
    std::string device_id;
    std::string expected_sha256;
    std::uint64_t expected_size_bytes = 0;
    std::string mime_type;
    clipqs::protocol::ItemKind kind = clipqs::protocol::ItemKind::Text;
    std::unique_ptr<clipqs::clipboard::TempItemWriter> writer;
};

struct HttpsDownloadHandle {
    bool ok = false;
    int http_status = 403;
    std::string error_code;
    std::string error_message;
    std::filesystem::path file_path;
    std::uint64_t size_bytes = 0;
    std::string mime_type;
    std::string sha256_hex;
};

class TransferCoordinator {
public:
    bool is_session_authenticated(std::string_view session_id) const;
    bool is_transfer_active_for_io(std::string_view transfer_id, std::string_view device_id) const;
    TransferCoordinator(
        clipqs::security::TrustStore& trust_store,
        clipqs::security::TransferAuthRegistry& auth_registry,
        clipqs::clipboard::ClipboardBridge& clipboard_bridge,
        clipqs::clipboard::TempTransferStorage& temp_storage,
        const clipqs::protocol::ProtocolLimits& limits = {});
    ~TransferCoordinator();

    TransferCoordinator(const TransferCoordinator&) = delete;
    TransferCoordinator& operator=(const TransferCoordinator&) = delete;

    void set_callbacks(UiEventCallbacks callbacks);
    UiEventCallbacks get_callbacks() const;
    void set_stream_abort_callbacks(
        AbortTransferStreamsCallback on_abort_transfer,
        AbortDeviceStreamsCallback on_abort_device);

    // Session lifecycle called by TLS/WSS server.
    std::string on_wss_connected(SessionOutboundSink sink);
    void on_wss_message(std::string_view session_id, std::string_view raw_json);
    void on_wss_disconnected(std::string_view session_id);

    // Outbound Windows -> Android send initiated explicitly by desktop user.
    TransferSnapshot start_send_from_windows_clipboard();

    // Cancels active transfer from Windows UI ("Hủy").
    bool cancel_active_transfer(std::string_view transfer_id = {});

    // Desktop user resolves AWAITING_SELECTION (multi-item chooser or manual confirmation).
    bool select_and_apply_item(std::string_view transfer_id, std::string_view item_id);
    bool reject_awaiting_transfer(std::string_view transfer_id);

    // Reads item preview safely ONLY for active AWAITING_SELECTION UI display (never logged!).
    bool get_staged_item_preview_for_ui(
        std::string_view transfer_id,
        std::string_view item_id,
        std::string& out_text_utf8,
        std::vector<std::uint8_t>& out_image_bytes,
        std::string& out_mime_type) const;

    // HTTPS binary transfer coordination invoked by TLS HTTP request handlers.
    HttpsUploadHandle begin_https_upload(
        std::string_view transfer_id,
        std::string_view item_id,
        std::string_view device_id,
        std::string_view bearer_token,
        std::uint64_t content_length);

    bool complete_https_upload(
        std::string_view transfer_id,
        std::string_view item_id,
        std::unique_ptr<clipqs::clipboard::TempItemWriter> writer,
        int& out_http_status,
        std::string& out_error_code,
        std::string& out_error_message);

    HttpsDownloadHandle begin_https_download(
        std::string_view transfer_id,
        std::string_view item_id,
        std::string_view device_id,
        std::string_view bearer_token);

    void finish_https_download(
        std::string_view transfer_id,
        std::string_view item_id,
        bool succeeded);

    bool handle_http_delete_transfer(
        std::string_view transfer_id,
        std::string_view device_id,
        std::string_view bearer_token,
        std::string& out_error_code,
        std::string& out_error_message);

    // Disconnects active sockets & revokes device trust immediately.
    bool revoke_device_and_disconnect(std::string_view device_id, std::string& out_error);

    // Periodic timer tick for expiry and temp cleanup.
    void tick_timeouts();

    // Inspection helpers for UI & automated tests.
    std::optional<PeerSessionInfo> active_peer() const;
    std::optional<TransferSnapshot> active_or_last_transfer() const;
    std::vector<AuditLogEntry> recent_audit_logs() const;

private:
    enum class AuthStage { AwaitingHello, AwaitingAuth, Authenticated, Closed };

    struct WssSessionState {
        std::string session_id;
        SessionOutboundSink sink;
        AuthStage auth_stage = AuthStage::AwaitingHello;
        std::string device_id;
        std::string device_name;
        std::string client_nonce;
        std::string server_nonce;
        int negotiated_version = clipqs::protocol::kProtocolVersion;
        std::int64_t last_peer_seq = 0;
        std::int64_t next_outbound_seq = 1;
        std::int64_t connected_at_ms = 0;
        std::unordered_set<std::string> seen_message_ids;
        std::deque<std::string> seen_message_order;
    };

    struct ActiveItemState {
        clipqs::protocol::ClipboardItemMeta meta;
        bool received = false;
        bool verified = false;
        std::string inline_text_utf8;
        std::filesystem::path staged_file_path;
        std::uint64_t bytes_transferred = 0;
    };

    struct ActiveTransferState {
        std::string transfer_id;
        std::string session_id;
        std::string device_id;
        std::string device_name;
        clipqs::protocol::Direction direction = clipqs::protocol::Direction::AndroidToWindows;
        clipqs::protocol::TransferState state = clipqs::protocol::TransferState::Idle;
        std::string transfer_token;
        std::int64_t created_at_ms = 0;
        std::int64_t expires_at_ms = 0;
        std::uint64_t total_bytes = 0;
        std::string error_code;
        std::string error_message;
        std::string applied_item_id;
        std::vector<ActiveItemState> items;
        std::vector<std::uint8_t> outgoing_image_bytes;  // Retained briefly only if needed before staging cleanup
    };

    static bool is_terminal_state(clipqs::protocol::TransferState st);
    TransferSnapshot make_snapshot_locked(const ActiveTransferState& tr) const;
    void record_audit_locked(
        std::string_view component,
        std::string_view event,
        std::string_view transfer_id = {},
        std::string_view device_id = {},
        std::string_view state = {},
        std::string_view error_code = {},
        std::string_view mime_type = {},
        std::uint64_t size_bytes = 0);

    void send_to_session_locked(WssSessionState& sess, const nlohmann::json& msg);
    void send_error_and_maybe_close_locked(
        WssSessionState& sess,
        std::string_view error_code,
        std::string_view error_message,
        std::string_view transfer_id,
        bool close_socket);

    void send_transfer_status_to_session_locked(
        const std::string& session_id,
        const ActiveTransferState& tr);

    void finalize_terminal_transfer_locked(
        ActiveTransferState& tr,
        clipqs::protocol::TransferState terminal_state,
        std::string_view error_code,
        std::string_view error_message,
        std::string_view applied_item_id = {},
        bool notify_peer = true);

    void remember_terminal_id_locked(const std::string& transfer_id);
    bool was_recently_completed_locked(std::string_view transfer_id) const;

    void handle_device_hello_locked(WssSessionState& sess, const nlohmann::json& j);
    void handle_device_auth_locked(WssSessionState& sess, const nlohmann::json& j);
    void handle_transfer_offer_locked(WssSessionState& sess, const nlohmann::json& j);
    void handle_transfer_accept_locked(WssSessionState& sess, const nlohmann::json& j);
    void handle_transfer_text_locked(WssSessionState& sess, const nlohmann::json& j);
    void handle_transfer_progress_locked(WssSessionState& sess, const nlohmann::json& j);
    void handle_transfer_status_locked(
        WssSessionState& sess,
        const nlohmann::json& j,
        std::string* out_abort_tid = nullptr);
    void handle_transfer_cancel_locked(
        WssSessionState& sess,
        const nlohmann::json& j,
        std::string* out_abort_tid = nullptr);
    void handle_ping_locked(WssSessionState& sess, const nlohmann::json& j);

    void finish_incoming_items_check_locked(
        std::unique_ptr<ActiveTransferState> finished_or_active);
    void apply_single_item_async_or_locked(
        std::string transfer_id,
        std::string item_id);

    clipqs::security::TrustStore& trust_store_;
    clipqs::security::TransferAuthRegistry& auth_registry_;
    clipqs::clipboard::ClipboardBridge& clipboard_bridge_;
    clipqs::clipboard::TempTransferStorage& temp_storage_;
    clipqs::protocol::ProtocolLimits limits_;

    mutable std::mutex mutex_;
    UiEventCallbacks callbacks_;
    AbortTransferStreamsCallback abort_transfer_streams_cb_;
    AbortDeviceStreamsCallback abort_device_streams_cb_;
    std::unordered_map<std::string, std::shared_ptr<WssSessionState>> sessions_;
    std::string active_authenticated_session_id_;
    bool starting_send_ = false;
    std::optional<ActiveTransferState> active_transfer_;
    std::optional<TransferSnapshot> last_transfer_snapshot_;
    std::deque<std::string> terminal_transfer_fifo_;
    std::unordered_set<std::string> terminal_transfer_set_;
    std::deque<AuditLogEntry> audit_logs_;
};

}  // namespace clipqs::transfer
