#include "transfer/transfer_coordinator.hpp"

#include "protocol/protocol_codec.hpp"
#include "security/crypto_win.hpp"

#include <algorithm>

namespace clipqs::transfer {
namespace {

constexpr std::size_t kMaxSeenMessageIds = 512;
constexpr std::size_t kMaxTerminalIdHistory = 256;
constexpr std::size_t kMaxAuditLogEntries = 300;

std::string json_opt_string(const nlohmann::json& j, const char* key) {
    if (!j.is_object() || !j.contains(key) || !j[key].is_string()) {
        return {};
    }
    return j[key].get<std::string>();
}

std::int64_t json_opt_int64(const nlohmann::json& j, const char* key, std::int64_t fallback = 0) {
    if (!j.is_object() || !j.contains(key)) {
        return fallback;
    }
    const auto& v = j[key];
    if (v.is_number_integer()) {
        return v.get<std::int64_t>();
    }
    return fallback;
}

}  // namespace

TransferCoordinator::TransferCoordinator(
    clipqs::security::TrustStore& trust_store,
    clipqs::security::TransferAuthRegistry& auth_registry,
    clipqs::clipboard::ClipboardBridge& clipboard_bridge,
    clipqs::clipboard::TempTransferStorage& temp_storage,
    const clipqs::protocol::ProtocolLimits& limits)
    : trust_store_(trust_store),
      auth_registry_(auth_registry),
      clipboard_bridge_(clipboard_bridge),
      temp_storage_(temp_storage),
      limits_(limits) {}

bool TransferCoordinator::is_session_authenticated(std::string_view session_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sessions_.find(std::string(session_id));
    return it != sessions_.end() && it->second->auth_stage == AuthStage::Authenticated;
}

bool TransferCoordinator::is_transfer_active_for_io(
    std::string_view transfer_id,
    std::string_view device_id) const {
    return auth_registry_.is_transfer_active_for_io(transfer_id, device_id, {}, trust_store_);
}

TransferCoordinator::~TransferCoordinator() = default;

void TransferCoordinator::set_callbacks(UiEventCallbacks callbacks) {
    std::lock_guard<std::mutex> lock(mutex_);
    callbacks_ = std::move(callbacks);
}

UiEventCallbacks TransferCoordinator::get_callbacks() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return callbacks_;
}

bool TransferCoordinator::is_terminal_state(clipqs::protocol::TransferState st) {
    using S = clipqs::protocol::TransferState;
    return st == S::Completed || st == S::Rejected || st == S::Cancelled ||
           st == S::Expired || st == S::Failed || st == S::IntegrityFailed;
}

TransferSnapshot TransferCoordinator::make_snapshot_locked(const ActiveTransferState& tr) const {
    TransferSnapshot snap;
    snap.transfer_id = tr.transfer_id;
    snap.device_id = tr.device_id;
    snap.device_name = tr.device_name;
    snap.direction = tr.direction;
    snap.state = tr.state;
    snap.error_code = tr.error_code;
    snap.error_message = tr.error_message;
    snap.applied_item_id = tr.applied_item_id;
    snap.created_at_ms = tr.created_at_ms;
    snap.expires_at_ms = tr.expires_at_ms;
    snap.total_bytes = tr.total_bytes;

    std::uint64_t done_bytes = 0;
    for (const auto& item : tr.items) {
        TransferItemSnapshot ti;
        ti.item_id = item.meta.item_id;
        ti.order = item.meta.order;
        ti.kind = item.meta.kind;
        ti.mime_type = item.meta.mime_type;
        ti.size_bytes = item.meta.size_bytes;
        ti.sha256 = item.meta.sha256;
        ti.transport = item.meta.payload_transport;
        ti.received = item.received;
        ti.verified = item.verified;
        ti.staged_file_path = item.staged_file_path;
        ti.text_preview_redacted =
            item.meta.kind == clipqs::protocol::ItemKind::Text
                ? ("Text (" + std::to_string(item.meta.size_bytes) + " bytes)")
                : ("Image (" + item.meta.mime_type + ", " + std::to_string(item.meta.size_bytes) + " bytes)");
        done_bytes += item.verified ? item.meta.size_bytes : item.bytes_transferred;
        snap.items.push_back(std::move(ti));
    }
    snap.bytes_transferred = done_bytes;
    return snap;
}

void TransferCoordinator::record_audit_locked(
    std::string_view component,
    std::string_view event,
    std::string_view transfer_id,
    std::string_view device_id,
    std::string_view state,
    std::string_view error_code,
    std::string_view mime_type,
    std::uint64_t size_bytes) {
    AuditLogEntry entry;
    entry.timestamp_ms = clipqs::security::now_unix_ms();
    entry.component = std::string(component);
    entry.event = std::string(event);
    entry.transfer_id = std::string(transfer_id);
    entry.device_id = std::string(device_id);
    entry.state = std::string(state);
    entry.error_code = std::string(error_code);
    entry.mime_type = std::string(mime_type);
    entry.size_bytes = size_bytes;

    if (audit_logs_.size() >= kMaxAuditLogEntries) {
        audit_logs_.pop_front();
    }
    audit_logs_.push_back(entry);

    if (callbacks_.on_audit_log) {
        callbacks_.on_audit_log(entry);
    }
}

void TransferCoordinator::send_to_session_locked(WssSessionState& sess, const nlohmann::json& msg) {
    if (sess.auth_stage == AuthStage::Closed || !sess.sink.send_text) {
        return;
    }
    const std::string text = msg.dump();
    sess.sink.send_text(text);
}

void TransferCoordinator::send_error_and_maybe_close_locked(
    WssSessionState& sess,
    std::string_view error_code,
    std::string_view error_message,
    std::string_view transfer_id,
    bool close_socket) {
    const std::int64_t seq = sess.next_outbound_seq++;
    const auto err_json = clipqs::protocol::make_error_message(
        clipqs::security::generate_uuid_v4(),
        seq,
        error_code,
        error_message,
        transfer_id);
    send_to_session_locked(sess, err_json);
    record_audit_locked("wss", "error_sent", transfer_id, sess.device_id, {}, error_code);
    if (close_socket && sess.sink.close_socket) {
        sess.auth_stage = AuthStage::Closed;
        sess.sink.close_socket(error_code);
    }
}

void TransferCoordinator::send_transfer_status_to_session_locked(
    const std::string& session_id,
    const ActiveTransferState& tr) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end() || it->second->auth_stage != AuthStage::Authenticated) {
        return;
    }
    auto& sess = *it->second;
    const std::int64_t seq = sess.next_outbound_seq++;
    const auto status_json = clipqs::protocol::make_transfer_status(
        clipqs::security::generate_uuid_v4(),
        seq,
        tr.transfer_id,
        tr.state,
        tr.error_code,
        tr.error_message,
        tr.applied_item_id);
    send_to_session_locked(sess, status_json);
}

void TransferCoordinator::remember_terminal_id_locked(const std::string& transfer_id) {
    if (terminal_transfer_set_.count(transfer_id) != 0) {
        return;
    }
    if (terminal_transfer_fifo_.size() >= kMaxTerminalIdHistory) {
        const std::string oldest = terminal_transfer_fifo_.front();
        terminal_transfer_fifo_.pop_front();
        terminal_transfer_set_.erase(oldest);
    }
    terminal_transfer_fifo_.push_back(transfer_id);
    terminal_transfer_set_.insert(transfer_id);
}

bool TransferCoordinator::was_recently_completed_locked(std::string_view transfer_id) const {
    return terminal_transfer_set_.count(std::string(transfer_id)) != 0;
}

void TransferCoordinator::finalize_terminal_transfer_locked(
    ActiveTransferState& tr,
    clipqs::protocol::TransferState terminal_state,
    std::string_view error_code,
    std::string_view error_message,
    std::string_view applied_item_id,
    bool notify_peer) {
    tr.state = terminal_state;
    tr.error_code = std::string(error_code);
    tr.error_message = std::string(error_message);
    tr.applied_item_id = std::string(applied_item_id);

    auth_registry_.remove_transfer(tr.transfer_id);
    temp_storage_.cleanup_transfer(tr.transfer_id);
    remember_terminal_id_locked(tr.transfer_id);

    if (notify_peer) {
        send_transfer_status_to_session_locked(tr.session_id, tr);
    }

    TransferSnapshot snap = make_snapshot_locked(tr);
    last_transfer_snapshot_ = snap;
    record_audit_locked(
        "transfer",
        clipqs::protocol::direction_to_string(tr.direction),
        tr.transfer_id,
        tr.device_id,
        clipqs::protocol::transfer_state_to_string(tr.state),
        tr.error_code,
        tr.items.empty() ? std::string_view{} : std::string_view(tr.items.front().meta.mime_type),
        tr.total_bytes);

    auto cb = callbacks_.on_transfer_updated;
    active_transfer_.reset();
    if (cb) {
        cb(snap);
    }
}

void TransferCoordinator::set_stream_abort_callbacks(
    AbortTransferStreamsCallback on_abort_transfer,
    AbortDeviceStreamsCallback on_abort_device) {
    std::lock_guard<std::mutex> lock(mutex_);
    abort_transfer_streams_cb_ = std::move(on_abort_transfer);
    abort_device_streams_cb_ = std::move(on_abort_device);
}

std::string TransferCoordinator::on_wss_connected(SessionOutboundSink sink) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto sess = std::make_shared<WssSessionState>();
    sess->session_id = clipqs::security::generate_uuid_v4();
    sess->sink = std::move(sink);
    sess->auth_stage = AuthStage::AwaitingHello;
    sess->connected_at_ms = clipqs::security::now_unix_ms();
    sessions_[sess->session_id] = sess;
    record_audit_locked("wss", "session_connected", {}, {}, "AWAITING_HELLO");
    return sess->session_id;
}

void TransferCoordinator::on_wss_disconnected(std::string_view session_id) {
    std::optional<PeerSessionInfo> peer_after;
    std::function<void(std::optional<PeerSessionInfo>)> on_peer_cb;
    std::function<void(const TransferSnapshot&)> on_tr_cb;
    std::optional<TransferSnapshot> fail_snap;
    std::string abort_tid;
    AbortTransferStreamsCallback abort_cb;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sessions_.find(std::string(session_id));
        if (it != sessions_.end()) {
            it->second->auth_stage = AuthStage::Closed;
            sessions_.erase(it);
        }

        auth_registry_.revoke_session_grants(session_id);

        if (active_authenticated_session_id_ == session_id) {
            active_authenticated_session_id_.clear();
            for (const auto& [sid, s] : sessions_) {
                if (s->auth_stage == AuthStage::Authenticated) {
                    active_authenticated_session_id_ = sid;
                    peer_after = PeerSessionInfo{
                        s->session_id,
                        s->device_id,
                        s->device_name,
                        true,
                        s->connected_at_ms};
                    break;
                }
            }
            on_peer_cb = callbacks_.on_peer_changed;
        }

        // Abort any in-flight transfer bound to the disconnected session (keep AwaitingSelection!).
        if (active_transfer_.has_value() &&
            active_transfer_->session_id == session_id &&
            active_transfer_->state != clipqs::protocol::TransferState::AwaitingSelection &&
            !is_terminal_state(active_transfer_->state)) {
            abort_tid = active_transfer_->transfer_id;
            abort_cb = abort_transfer_streams_cb_;
            active_transfer_->state = clipqs::protocol::TransferState::Failed;
            active_transfer_->error_code = "ERR_CANCELLED";
            active_transfer_->error_message = "Peer disconnected before transfer completion";
            auth_registry_.remove_transfer(active_transfer_->transfer_id);
            remember_terminal_id_locked(active_transfer_->transfer_id);
            fail_snap = make_snapshot_locked(*active_transfer_);
            last_transfer_snapshot_ = fail_snap;
            on_tr_cb = callbacks_.on_transfer_updated;
            active_transfer_.reset();
        }
        record_audit_locked("wss", "session_disconnected");
    }

    // Abort stalled HTTPS upload sockets BEFORE cleaning up temp files so writers close first,
    // and never hold coordinator mutex_ during filesystem I/O.
    if (!abort_tid.empty() && abort_cb) {
        abort_cb(abort_tid);
    }
    if (!abort_tid.empty()) {
        temp_storage_.cleanup_transfer(abort_tid);
    }
    if (fail_snap.has_value() && on_tr_cb) {
        on_tr_cb(*fail_snap);
    }
    if (on_peer_cb) {
        on_peer_cb(peer_after);
    }
}

void TransferCoordinator::on_wss_message(std::string_view session_id, std::string_view raw_json) {
    std::string abort_tid;
    AbortTransferStreamsCallback abort_cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sessions_.find(std::string(session_id));
        if (it == sessions_.end() || it->second->auth_stage == AuthStage::Closed) {
            return;
        }
        WssSessionState& sess = *it->second;

        nlohmann::json j;
        std::string type;
        std::string msg_id;
        std::int64_t seq = 0;
        const auto parse_res = clipqs::protocol::parse_envelope_json(
            raw_json,
            static_cast<std::size_t>(limits_.max_control_message_bytes),
            j,
            type,
            msg_id,
            seq);
        if (!parse_res.ok) {
            send_error_and_maybe_close_locked(
                sess,
                parse_res.error_code,
                parse_res.error_message,
                {},
                parse_res.error_code == "ERR_UNSUPPORTED_VERSION");
            return;
        }

        if (seq <= sess.last_peer_seq || sess.seen_message_ids.count(msg_id) != 0) {
            send_error_and_maybe_close_locked(
                sess,
                "ERR_REPLAY_DETECTED",
                "Non-monotonic seq or duplicate messageId",
                {},
                sess.auth_stage != AuthStage::Authenticated);
            return;
        }
        sess.last_peer_seq = seq;
        if (sess.seen_message_order.size() >= kMaxSeenMessageIds) {
            sess.seen_message_ids.erase(sess.seen_message_order.front());
            sess.seen_message_order.pop_front();
        }
        sess.seen_message_order.push_back(msg_id);
        sess.seen_message_ids.insert(msg_id);

        if (sess.auth_stage == AuthStage::AwaitingHello) {
            if (type != "device.hello") {
                send_error_and_maybe_close_locked(sess, "ERR_UNAUTHORIZED", "Expected device.hello first", {}, true);
                return;
            }
            handle_device_hello_locked(sess, j);
            return;
        }

        if (sess.auth_stage == AuthStage::AwaitingAuth) {
            if (type != "device.auth") {
                send_error_and_maybe_close_locked(sess, "ERR_UNAUTHORIZED", "Expected device.auth", {}, true);
                return;
            }
            handle_device_auth_locked(sess, j);
            return;
        }

        if (sess.auth_stage != AuthStage::Authenticated) {
            return;
        }

        // Re-check trust store on every post-auth message so immediate revocation applies instantly.
        if (!trust_store_.find_device(sess.device_id).has_value()) {
            send_error_and_maybe_close_locked(sess, "ERR_UNAUTHORIZED", "Device has been revoked", {}, true);
            return;
        }

        if (type == "transfer.offer") {
            handle_transfer_offer_locked(sess, j);
        } else if (type == "transfer.accept") {
            handle_transfer_accept_locked(sess, j);
        } else if (type == "transfer.text") {
            handle_transfer_text_locked(sess, j);
        } else if (type == "transfer.progress") {
            handle_transfer_progress_locked(sess, j);
        } else if (type == "transfer.status") {
            handle_transfer_status_locked(sess, j, &abort_tid);
        } else if (type == "transfer.cancel") {
            handle_transfer_cancel_locked(sess, j, &abort_tid);
        } else if (type == "ping") {
            handle_ping_locked(sess, j);
        } else {
            send_error_and_maybe_close_locked(
                sess,
                "ERR_MALFORMED_MESSAGE",
                "Unsupported control message type: " + type,
                {},
                false);
        }
        if (!abort_tid.empty()) {
            abort_cb = abort_transfer_streams_cb_;
        }
    }
    if (!abort_tid.empty() && abort_cb) {
        abort_cb(abort_tid);
    }
}

void TransferCoordinator::handle_device_hello_locked(WssSessionState& sess, const nlohmann::json& j) {
    clipqs::protocol::DeviceHello hello;
    const auto res = clipqs::protocol::parse_device_hello(j, hello);
    if (!res.ok) {
        send_error_and_maybe_close_locked(sess, res.error_code, res.error_message, {}, true);
        return;
    }

    if (hello.min_supported_version > clipqs::protocol::kProtocolVersion ||
        hello.max_supported_version < clipqs::protocol::kProtocolVersion) {
        send_error_and_maybe_close_locked(
            sess,
            "ERR_UNSUPPORTED_VERSION",
            "No common protocolVersion supported",
            {},
            true);
        return;
    }

    const auto trusted = trust_store_.find_device(hello.device_id);
    if (!trusted.has_value()) {
        send_error_and_maybe_close_locked(
            sess,
            "ERR_UNAUTHORIZED",
            "Device is not paired or has been revoked",
            {},
            true);
        return;
    }

    const auto id_opt = trust_store_.get_identity();
    if (!id_opt.has_value()) {
        send_error_and_maybe_close_locked(sess, "ERR_INTERNAL", "Server identity missing", {}, true);
        return;
    }

    sess.device_id = hello.device_id;
    sess.device_name = !hello.device_name.empty() ? hello.device_name : trusted->device_name;
    sess.client_nonce = hello.client_nonce;
    sess.server_nonce = clipqs::security::generate_random_token_base64url(24);
    sess.negotiated_version = clipqs::protocol::kProtocolVersion;
    sess.auth_stage = AuthStage::AwaitingAuth;

    const std::int64_t seq = sess.next_outbound_seq++;
    send_to_session_locked(
        sess,
        clipqs::protocol::make_device_challenge(
            clipqs::security::generate_uuid_v4(),
            seq,
            sess.session_id,
            id_opt->server_id,
            sess.server_nonce,
            sess.negotiated_version));
}

void TransferCoordinator::handle_device_auth_locked(WssSessionState& sess, const nlohmann::json& j) {
    const std::string session_id = json_opt_string(j, "sessionId");
    const std::string auth_proof = json_opt_string(j, "authProof");
    if (session_id != sess.session_id || auth_proof.empty()) {
        send_error_and_maybe_close_locked(sess, "ERR_UNAUTHORIZED", "Mismatched sessionId or missing authProof", {}, true);
        return;
    }

    const auto trusted = trust_store_.find_device(sess.device_id);
    const auto id_opt = trust_store_.get_identity();
    if (!trusted.has_value() || !id_opt.has_value()) {
        send_error_and_maybe_close_locked(sess, "ERR_UNAUTHORIZED", "Trusted device removed", {}, true);
        return;
    }

    std::vector<std::uint8_t> secret_raw;
    if (!clipqs::security::base64url_decode(trusted->device_secret_base64url, secret_raw) ||
        secret_raw.empty()) {
        send_error_and_maybe_close_locked(sess, "ERR_INTERNAL", "Corrupt stored device secret", {}, true);
        return;
    }

    const std::string transcript = clipqs::protocol::build_auth_transcript(
        sess.session_id,
        sess.server_nonce,
        sess.client_nonce,
        sess.device_id,
        id_opt->server_id);
    const std::vector<std::uint8_t> msg_bytes(transcript.begin(), transcript.end());
    const auto mac = clipqs::security::hmac_sha256(secret_raw, msg_bytes);
    const std::string expected_proof = clipqs::security::base64url_encode(mac);
    std::fill(secret_raw.begin(), secret_raw.end(), 0);

    if (!clipqs::security::constant_time_equal_str(auth_proof, expected_proof)) {
        record_audit_locked("auth", "device_auth_failed", {}, sess.device_id, {}, "ERR_UNAUTHORIZED");
        send_error_and_maybe_close_locked(sess, "ERR_UNAUTHORIZED", "Invalid authProof", {}, true);
        return;
    }

    sess.auth_stage = AuthStage::Authenticated;
    active_authenticated_session_id_ = sess.session_id;
    trust_store_.touch_device_last_seen(sess.device_id, clipqs::security::now_unix_ms());

    const std::int64_t seq = sess.next_outbound_seq++;
    send_to_session_locked(
        sess,
        clipqs::protocol::make_device_ready(
            clipqs::security::generate_uuid_v4(),
            seq,
            sess.session_id,
            id_opt->server_id,
            id_opt->server_name,
            limits_));

    record_audit_locked("auth", "device_ready", {}, sess.device_id, "AUTHENTICATED");

    if (callbacks_.on_peer_changed) {
        callbacks_.on_peer_changed(PeerSessionInfo{
            sess.session_id,
            sess.device_id,
            sess.device_name,
            true,
            sess.connected_at_ms});
    }
}

void TransferCoordinator::handle_transfer_offer_locked(WssSessionState& sess, const nlohmann::json& j) {
    clipqs::protocol::TransferOffer offer;
    const auto parse_res = clipqs::protocol::parse_transfer_offer(j, limits_, offer);
    if (!parse_res.ok) {
        const std::string tid = j.contains("transferId") && j["transferId"].is_string()
                                    ? j["transferId"].get<std::string>()
                                    : "";
        if (!tid.empty()) {
            const std::int64_t seq = sess.next_outbound_seq++;
            send_to_session_locked(
                sess,
                clipqs::protocol::make_transfer_status(
                    clipqs::security::generate_uuid_v4(),
                    seq,
                    tid,
                    clipqs::protocol::TransferState::Rejected,
                    parse_res.error_code,
                    parse_res.error_message));
        } else {
            send_error_and_maybe_close_locked(sess, parse_res.error_code, parse_res.error_message, {}, false);
        }
        return;
    }

    if (offer.direction != clipqs::protocol::Direction::AndroidToWindows ||
        offer.sender_device_id != sess.device_id) {
        const std::int64_t seq = sess.next_outbound_seq++;
        send_to_session_locked(
            sess,
            clipqs::protocol::make_transfer_status(
                clipqs::security::generate_uuid_v4(),
                seq,
                offer.transfer_id,
                clipqs::protocol::TransferState::Rejected,
                "ERR_UNAUTHORIZED",
                "Invalid direction or senderDeviceId"));
        return;
    }

    if (was_recently_completed_locked(offer.transfer_id) ||
        (active_transfer_.has_value() && active_transfer_->transfer_id == offer.transfer_id)) {
        const std::int64_t seq = sess.next_outbound_seq++;
        send_to_session_locked(
            sess,
            clipqs::protocol::make_transfer_status(
                clipqs::security::generate_uuid_v4(),
                seq,
                offer.transfer_id,
                clipqs::protocol::TransferState::Rejected,
                "ERR_REPLAY_DETECTED",
                "Duplicate transferId rejected"));
        return;
    }

    const std::int64_t now = clipqs::security::now_unix_ms();
    if (starting_send_) {
        const std::int64_t seq = sess.next_outbound_seq++;
        send_to_session_locked(
            sess,
            clipqs::protocol::make_transfer_status(
                clipqs::security::generate_uuid_v4(),
                seq,
                offer.transfer_id,
                clipqs::protocol::TransferState::Rejected,
                "ERR_CONCURRENT_TRANSFER",
                "Desktop transfer is starting"));
        return;
    }
    if (active_transfer_.has_value()) {
        if (now > active_transfer_->expires_at_ms && !is_terminal_state(active_transfer_->state)) {
            finalize_terminal_transfer_locked(
                *active_transfer_,
                clipqs::protocol::TransferState::Expired,
                "ERR_EXPIRED",
                "Previous transfer expired");
        } else if (!is_terminal_state(active_transfer_->state)) {
            const std::int64_t seq = sess.next_outbound_seq++;
            send_to_session_locked(
                sess,
                clipqs::protocol::make_transfer_status(
                    clipqs::security::generate_uuid_v4(),
                    seq,
                    offer.transfer_id,
                    clipqs::protocol::TransferState::Rejected,
                    "ERR_CONCURRENT_TRANSFER",
                    "Another transfer is currently in progress"));
            return;
        }
    }

    ActiveTransferState tr;
    tr.transfer_id = offer.transfer_id;
    tr.session_id = sess.session_id;
    tr.device_id = sess.device_id;
    tr.device_name = sess.device_name;
    tr.direction = clipqs::protocol::Direction::AndroidToWindows;
    tr.state = clipqs::protocol::TransferState::Accepted;
    tr.transfer_token = clipqs::security::generate_random_token_base64url(32);
    tr.created_at_ms = now;
    tr.expires_at_ms = now + static_cast<std::int64_t>(limits_.transfer_expiry_seconds) * 1000LL;

    std::uint64_t total_bytes = 0;
    for (const auto& item : offer.items) {
        total_bytes += item.size_bytes;
        ActiveItemState st;
        st.meta = item;
        tr.items.push_back(std::move(st));
    }
    tr.total_bytes = total_bytes;

    auth_registry_.register_transfer(
        tr.transfer_id,
        tr.session_id,
        tr.device_id,
        tr.direction,
        tr.transfer_token,
        tr.expires_at_ms,
        offer.items);

    active_transfer_ = std::move(tr);

    const std::int64_t seq = sess.next_outbound_seq++;
    send_to_session_locked(
        sess,
        clipqs::protocol::make_transfer_accept(
            clipqs::security::generate_uuid_v4(),
            seq,
            active_transfer_->transfer_id,
            active_transfer_->transfer_token,
            active_transfer_->expires_at_ms));

    record_audit_locked(
        "transfer",
        "offer_accepted",
        active_transfer_->transfer_id,
        sess.device_id,
        "ACCEPTED",
        {},
        offer.items.front().mime_type,
        total_bytes);

    if (callbacks_.on_transfer_updated) {
        callbacks_.on_transfer_updated(make_snapshot_locked(*active_transfer_));
    }
}

void TransferCoordinator::handle_transfer_accept_locked(WssSessionState& sess, const nlohmann::json& j) {
    const std::string tid = json_opt_string(j, "transferId");
    if (!active_transfer_.has_value() ||
        active_transfer_->transfer_id != tid ||
        active_transfer_->direction != clipqs::protocol::Direction::WindowsToAndroid ||
        active_transfer_->session_id != sess.session_id ||
        active_transfer_->state != clipqs::protocol::TransferState::Offered) {
        return;
    }
    if (active_transfer_->items.empty()) {
        return;
    }
    active_transfer_->state = clipqs::protocol::TransferState::Transferring;
    const auto& item = active_transfer_->items.front();
    if (item.meta.payload_transport == clipqs::protocol::PayloadTransport::WssInline) {
        const std::int64_t seq = sess.next_outbound_seq++;
        send_to_session_locked(
            sess,
            clipqs::protocol::make_transfer_text(
                clipqs::security::generate_uuid_v4(),
                seq,
                active_transfer_->transfer_id,
                item.meta.item_id,
                item.inline_text_utf8));
        active_transfer_->items.front().bytes_transferred = item.meta.size_bytes;
        active_transfer_->items.front().verified = true;
    }
    if (callbacks_.on_transfer_updated) {
        callbacks_.on_transfer_updated(make_snapshot_locked(*active_transfer_));
    }
}

void TransferCoordinator::handle_transfer_text_locked(WssSessionState& sess, const nlohmann::json& j) {
    const std::string tid = json_opt_string(j, "transferId");
    const std::string item_id = json_opt_string(j, "itemId");
    if (!j.contains("text") || !j["text"].is_string()) {
        send_error_and_maybe_close_locked(sess, "ERR_MALFORMED_MESSAGE", "Missing text field", tid, false);
        return;
    }
    const std::string text_utf8 = j["text"].get<std::string>();
    if (text_utf8.find('\0') != std::string::npos) {
        send_error_and_maybe_close_locked(sess, "ERR_MALFORMED_MESSAGE", "Text contains embedded NUL byte", tid, false);
        return;
    }

    if (!active_transfer_.has_value() ||
        active_transfer_->transfer_id != tid ||
        active_transfer_->session_id != sess.session_id ||
        active_transfer_->direction != clipqs::protocol::Direction::AndroidToWindows) {
        send_error_and_maybe_close_locked(sess, "ERR_TOKEN_INVALID", "No matching active incoming transfer", tid, false);
        return;
    }

    if (clipqs::security::now_unix_ms() > active_transfer_->expires_at_ms) {
        finalize_terminal_transfer_locked(
            *active_transfer_,
            clipqs::protocol::TransferState::Expired,
            "ERR_EXPIRED",
            "Transfer expired before text arrival");
        return;
    }

    if (active_transfer_->items.size() != 1 ||
        active_transfer_->items.front().meta.item_id != item_id ||
        active_transfer_->items.front().meta.payload_transport != clipqs::protocol::PayloadTransport::WssInline ||
        active_transfer_->items.front().received) {
        finalize_terminal_transfer_locked(
            *active_transfer_,
            clipqs::protocol::TransferState::Failed,
            "ERR_MALFORMED_MESSAGE",
            "Unexpected transfer.text payload for active offer");
        return;
    }

    ActiveItemState& item = active_transfer_->items.front();
    if (text_utf8.size() != item.meta.size_bytes) {
        finalize_terminal_transfer_locked(
            *active_transfer_,
            clipqs::protocol::TransferState::IntegrityFailed,
            "ERR_SIZE_MISMATCH",
            "Inline text sizeBytes mismatch");
        return;
    }

    const std::string actual_sha = clipqs::security::sha256_hex(
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text_utf8.data()), text_utf8.size()));
    if (!clipqs::security::constant_time_equal_str(actual_sha, item.meta.sha256)) {
        finalize_terminal_transfer_locked(
            *active_transfer_,
            clipqs::protocol::TransferState::IntegrityFailed,
            "ERR_HASH_MISMATCH",
            "Inline text SHA-256 mismatch");
        return;
    }

    item.inline_text_utf8 = text_utf8;
    item.bytes_transferred = text_utf8.size();
    item.received = true;
    item.verified = true;

    finish_incoming_items_check_locked(nullptr);
}

void TransferCoordinator::handle_transfer_progress_locked(
    WssSessionState& sess,
    const nlohmann::json& j) {
    clipqs::protocol::TransferProgress prog;
    const auto res = clipqs::protocol::parse_transfer_progress(j, limits_, prog);
    if (!res.ok) {
        send_error_and_maybe_close_locked(sess, res.error_code, res.error_message, {}, false);
        return;
    }
    if (!active_transfer_.has_value() ||
        active_transfer_->transfer_id != prog.transfer_id ||
        active_transfer_->session_id != sess.session_id ||
        is_terminal_state(active_transfer_->state)) {
        return;
    }
    if (callbacks_.on_transfer_updated) {
        callbacks_.on_transfer_updated(make_snapshot_locked(*active_transfer_));
    }
}

void TransferCoordinator::handle_transfer_status_locked(
    WssSessionState& sess,
    const nlohmann::json& j,
    std::string* out_abort_tid) {
    const std::string tid = json_opt_string(j, "transferId");
    const std::string state_str = json_opt_string(j, "state");
    const std::string err_code = json_opt_string(j, "errorCode");
    const std::string err_msg = json_opt_string(j, "errorMessage");
    const std::string applied_item_id = json_opt_string(j, "appliedItemId");

    if (!active_transfer_.has_value() ||
        active_transfer_->transfer_id != tid ||
        active_transfer_->session_id != sess.session_id ||
        is_terminal_state(active_transfer_->state)) {
        return;
    }

    if (active_transfer_->direction == clipqs::protocol::Direction::WindowsToAndroid) {
        using S = clipqs::protocol::TransferState;
        const bool all_payload_sent = std::all_of(
            active_transfer_->items.begin(),
            active_transfer_->items.end(),
            [](const ActiveItemState& item) { return item.verified; });
        if (state_str == "COMPLETED") {
            const bool valid_src =
                active_transfer_->state == S::Transferring ||
                active_transfer_->state == S::Received ||
                active_transfer_->state == S::Applying;
            if (!valid_src || !all_payload_sent) {
                if (out_abort_tid) *out_abort_tid = tid;
                finalize_terminal_transfer_locked(
                    *active_transfer_,
                    S::Failed,
                    "ERR_MALFORMED_MESSAGE",
                    "Peer reported COMPLETED before payload delivery finished",
                    {},
                    false);
                return;
            }
            finalize_terminal_transfer_locked(
                *active_transfer_,
                S::Completed,
                {},
                {},
                applied_item_id.empty() ? "item-1" : applied_item_id,
                false);
        } else if (state_str == "REJECTED") {
            if (out_abort_tid) *out_abort_tid = tid;
            finalize_terminal_transfer_locked(*active_transfer_, S::Rejected, err_code, err_msg, {}, false);
        } else if (state_str == "CANCELLED") {
            if (out_abort_tid) *out_abort_tid = tid;
            finalize_terminal_transfer_locked(*active_transfer_, S::Cancelled, err_code.empty() ? "ERR_CANCELLED" : err_code, err_msg, {}, false);
        } else if (state_str == "EXPIRED") {
            if (out_abort_tid) *out_abort_tid = tid;
            finalize_terminal_transfer_locked(*active_transfer_, S::Expired, "ERR_EXPIRED", err_msg, {}, false);
        } else if (state_str == "INTEGRITY_FAILED") {
            if (out_abort_tid) *out_abort_tid = tid;
            finalize_terminal_transfer_locked(*active_transfer_, S::IntegrityFailed, err_code, err_msg, {}, false);
        } else if (state_str == "FAILED") {
            if (out_abort_tid) *out_abort_tid = tid;
            finalize_terminal_transfer_locked(*active_transfer_, S::Failed, err_code, err_msg, {}, false);
        } else if (state_str == "RECEIVED") {
            if ((active_transfer_->state != S::Transferring && active_transfer_->state != S::Accepted) || !all_payload_sent) {
                return;
            }
            active_transfer_->state = S::Received;
            if (callbacks_.on_transfer_updated) {
                callbacks_.on_transfer_updated(make_snapshot_locked(*active_transfer_));
            }
        } else if (state_str == "APPLYING") {
            if ((active_transfer_->state != S::Transferring && active_transfer_->state != S::Received) || !all_payload_sent) {
                return;
            }
            active_transfer_->state = S::Applying;
            if (callbacks_.on_transfer_updated) {
                callbacks_.on_transfer_updated(make_snapshot_locked(*active_transfer_));
            }
        }
    }
}

void TransferCoordinator::handle_transfer_cancel_locked(
    WssSessionState& sess,
    const nlohmann::json& j,
    std::string* out_abort_tid) {
    const std::string tid = json_opt_string(j, "transferId");
    if (!active_transfer_.has_value() ||
        active_transfer_->transfer_id != tid ||
        active_transfer_->session_id != sess.session_id) {
        return;
    }
    const std::string reason_raw = json_opt_string(j, "reason");
    const std::string reason = reason_raw.empty() ? "Cancelled by peer" : reason_raw;
    if (out_abort_tid) {
        *out_abort_tid = tid;
    }
    auth_registry_.cancel_transfer(tid);
    finalize_terminal_transfer_locked(
        *active_transfer_,
        clipqs::protocol::TransferState::Cancelled,
        "ERR_CANCELLED",
        reason,
        {},
        false);
}

void TransferCoordinator::handle_ping_locked(WssSessionState& sess, const nlohmann::json& j) {
    const std::int64_t ts = json_opt_int64(j, "timestampMs", clipqs::security::now_unix_ms());
    const std::int64_t seq = sess.next_outbound_seq++;
    nlohmann::json pong = {
        {"protocolVersion", clipqs::protocol::kProtocolVersion},
        {"type", "pong"},
        {"messageId", clipqs::security::generate_uuid_v4()},
        {"seq", seq},
        {"timestampMs", ts},
    };
    send_to_session_locked(sess, pong);
}

void TransferCoordinator::finish_incoming_items_check_locked(
    std::unique_ptr<ActiveTransferState>) {
    if (!active_transfer_.has_value()) {
        return;
    }
    auto& tr = *active_transfer_;
    const bool all_verified = std::all_of(tr.items.begin(), tr.items.end(), [](const ActiveItemState& item) {
        return item.received && item.verified;
    });
    if (!all_verified) {
        tr.state = clipqs::protocol::TransferState::Transferring;
        if (callbacks_.on_transfer_updated) {
            callbacks_.on_transfer_updated(make_snapshot_locked(tr));
        }
        return;
    }

    tr.state = clipqs::protocol::TransferState::Received;
    send_transfer_status_to_session_locked(tr.session_id, tr);

    const auto settings = trust_store_.load_settings();
    if (tr.items.size() > 1 || settings.require_receive_confirmation) {
        tr.state = clipqs::protocol::TransferState::AwaitingSelection;
        send_transfer_status_to_session_locked(tr.session_id, tr);
        TransferSnapshot snap = make_snapshot_locked(tr);
        if (callbacks_.on_transfer_updated) {
            callbacks_.on_transfer_updated(snap);
        }
        if (callbacks_.on_selection_required) {
            callbacks_.on_selection_required(snap);
        }
        return;
    }

    // Auto-apply single item cleanly.
    const auto& chosen = tr.items.front();
    tr.state = clipqs::protocol::TransferState::Applying;
    send_transfer_status_to_session_locked(tr.session_id, tr);

    clipqs::clipboard::ClipboardApplyResult apply_res;
    if (chosen.meta.kind == clipqs::protocol::ItemKind::Text) {
        if (chosen.meta.payload_transport == clipqs::protocol::PayloadTransport::WssInline) {
            apply_res = clipboard_bridge_.apply_text(chosen.inline_text_utf8);
        } else {
            apply_res = clipboard_bridge_.apply_text_file(chosen.staged_file_path);
        }
    } else {
        apply_res = clipboard_bridge_.apply_encoded_image_file(
            chosen.staged_file_path,
            chosen.meta.mime_type);
    }

    if (apply_res.ok) {
        finalize_terminal_transfer_locked(
            tr,
            clipqs::protocol::TransferState::Completed,
            {},
            {},
            chosen.meta.item_id);
    } else {
        finalize_terminal_transfer_locked(
            tr,
            clipqs::protocol::TransferState::Failed,
            apply_res.error_code,
            apply_res.error_message);
    }
}

TransferSnapshot TransferCoordinator::start_send_from_windows_clipboard() {
    TransferSnapshot result_snap;
    result_snap.direction = clipqs::protocol::Direction::WindowsToAndroid;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (active_authenticated_session_id_.empty() ||
            sessions_.find(active_authenticated_session_id_) == sessions_.end()) {
            result_snap.state = clipqs::protocol::TransferState::Failed;
            result_snap.error_code = "ERR_UNAUTHORIZED";
            result_snap.error_message = "No paired phone currently connected";
            return result_snap;
        }
        if (starting_send_) {
            result_snap.state = clipqs::protocol::TransferState::Rejected;
            result_snap.error_code = "ERR_CONCURRENT_TRANSFER";
            result_snap.error_message = "Another transfer is already starting";
            return result_snap;
        }
        if (active_transfer_.has_value() && !is_terminal_state(active_transfer_->state)) {
            if (clipqs::security::now_unix_ms() > active_transfer_->expires_at_ms) {
                finalize_terminal_transfer_locked(
                    *active_transfer_,
                    clipqs::protocol::TransferState::Expired,
                    "ERR_EXPIRED",
                    "Previous transfer expired");
            } else {
                result_snap.state = clipqs::protocol::TransferState::Rejected;
                result_snap.error_code = "ERR_CONCURRENT_TRANSFER";
                result_snap.error_message = "Another transfer is already in progress";
                return result_snap;
            }
        }
        starting_send_ = true;
    }

    struct StartingGuard {
        std::mutex& m;
        bool& flag;
        ~StartingGuard() {
            std::lock_guard<std::mutex> lk(m);
            flag = false;
        }
    } starting_guard{mutex_, starting_send_};

    // Read clipboard synchronously off mutex (uses ClipboardBridge's STA owner thread).
    const auto captured = clipboard_bridge_.capture_current_clipboard();
    if (!captured.ok) {
        result_snap.state = clipqs::protocol::TransferState::Failed;
        result_snap.error_code = captured.error_code;
        result_snap.error_message = captured.error_message;
        return result_snap;
    }

    const std::string transfer_id = clipqs::security::generate_uuid_v4();
    const std::string item_id = "item-1";

    clipqs::protocol::ClipboardItemMeta item_meta;
    item_meta.item_id = item_id;
    item_meta.order = 0;
    item_meta.kind = captured.kind;
    item_meta.mime_type = captured.mime_type;
    item_meta.sha256 = captured.sha256_hex;

    std::filesystem::path staged_path;
    bool use_wss_inline = false;
    if (captured.kind == clipqs::protocol::ItemKind::Text &&
        captured.text_utf8.size() <= limits_.inline_text_threshold_bytes) {
        // Measure serialized JSON frame using max realistic seq digits so escaping cannot push > 64 KiB.
        const std::size_t serialized_len = clipqs::protocol::make_transfer_text(
            "00000000-0000-0000-0000-000000000000",
            9999999999LL,
            transfer_id,
            item_id,
            captured.text_utf8).dump().size();
        use_wss_inline = serialized_len <= limits_.max_control_message_bytes;
    }

    if (use_wss_inline) {
        item_meta.size_bytes = captured.text_utf8.size();
        item_meta.payload_transport = clipqs::protocol::PayloadTransport::WssInline;
    } else {
        item_meta.payload_transport = clipqs::protocol::PayloadTransport::Https;
        clipqs::clipboard::StoredTransferItem stored;
        std::string store_err;
        if (captured.kind == clipqs::protocol::ItemKind::Text) {
            item_meta.size_bytes = captured.text_utf8.size();
            const auto span = std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(captured.text_utf8.data()),
                captured.text_utf8.size());
            if (!temp_storage_.store_bytes_streaming(
                    transfer_id, item_id, span, limits_.max_text_utf8_bytes, stored, store_err)) {
                result_snap.state = clipqs::protocol::TransferState::Failed;
                result_snap.error_code = "ERR_INTERNAL";
                result_snap.error_message = store_err;
                return result_snap;
            }
        } else {
            item_meta.size_bytes = captured.encoded_bytes.size();
            if (!temp_storage_.store_bytes_streaming(
                    transfer_id, item_id, captured.encoded_bytes, limits_.max_image_encoded_bytes, stored, store_err)) {
                result_snap.state = clipqs::protocol::TransferState::Failed;
                result_snap.error_code = "ERR_INTERNAL";
                result_snap.error_message = store_err;
                return result_snap;
            }
        }
        staged_path = std::move(stored.file_path);
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (active_transfer_.has_value() && !is_terminal_state(active_transfer_->state)) {
        temp_storage_.cleanup_transfer(transfer_id);
        result_snap.state = clipqs::protocol::TransferState::Rejected;
        result_snap.error_code = "ERR_CONCURRENT_TRANSFER";
        result_snap.error_message = "Another transfer took the active slot during capture";
        return result_snap;
    }
    auto sess_it = sessions_.find(active_authenticated_session_id_);
    if (sess_it == sessions_.end() || sess_it->second->auth_stage != AuthStage::Authenticated) {
        temp_storage_.cleanup_transfer(transfer_id);
        result_snap.state = clipqs::protocol::TransferState::Failed;
        result_snap.error_code = "ERR_UNAUTHORIZED";
        result_snap.error_message = "Connected phone disconnected";
        return result_snap;
    }
    const auto id_opt = trust_store_.get_identity();
    if (!id_opt.has_value()) {
        temp_storage_.cleanup_transfer(transfer_id);
        result_snap.state = clipqs::protocol::TransferState::Failed;
        result_snap.error_code = "ERR_INTERNAL";
        result_snap.error_message = "Server identity missing";
        return result_snap;
    }

    WssSessionState& sess = *sess_it->second;
    const std::int64_t now = clipqs::security::now_unix_ms();
    const std::int64_t expires = now + static_cast<std::int64_t>(limits_.transfer_expiry_seconds) * 1000LL;
    const std::string token = clipqs::security::generate_random_token_base64url(32);

    ActiveTransferState tr;
    tr.transfer_id = transfer_id;
    tr.session_id = sess.session_id;
    tr.device_id = sess.device_id;
    tr.device_name = sess.device_name;
    tr.direction = clipqs::protocol::Direction::WindowsToAndroid;
    tr.state = clipqs::protocol::TransferState::Offered;
    tr.transfer_token = token;
    tr.created_at_ms = now;
    tr.expires_at_ms = expires;
    tr.total_bytes = item_meta.size_bytes;

    ActiveItemState item_state;
    item_state.meta = item_meta;
    if (item_meta.payload_transport == clipqs::protocol::PayloadTransport::WssInline) {
        item_state.inline_text_utf8 = captured.text_utf8;
    }
    item_state.staged_file_path = staged_path;
    tr.items.push_back(std::move(item_state));

    clipqs::protocol::TransferOffer offer;
    offer.protocol_version = clipqs::protocol::kProtocolVersion;
    offer.message_id = clipqs::security::generate_uuid_v4();
    offer.seq = sess.next_outbound_seq++;
    offer.transfer_id = transfer_id;
    offer.sender_device_id = id_opt->server_id;
    offer.direction = clipqs::protocol::Direction::WindowsToAndroid;
    offer.created_at_ms = now;
    offer.transfer_token = token;
    offer.expires_at_ms = expires;
    offer.items = {item_meta};

    auth_registry_.register_transfer(
        tr.transfer_id,
        tr.session_id,
        tr.device_id,
        tr.direction,
        tr.transfer_token,
        tr.expires_at_ms,
        offer.items);

    active_transfer_ = std::move(tr);
    send_to_session_locked(sess, clipqs::protocol::make_transfer_offer_json(offer));

    record_audit_locked(
        "transfer",
        "windows_offer_sent",
        transfer_id,
        sess.device_id,
        "OFFERED",
        {},
        item_meta.mime_type,
        item_meta.size_bytes);

    result_snap = make_snapshot_locked(*active_transfer_);
    if (callbacks_.on_transfer_updated) {
        callbacks_.on_transfer_updated(result_snap);
    }
    return result_snap;
}

bool TransferCoordinator::cancel_active_transfer(std::string_view transfer_id) {
    std::string abort_tid;
    AbortTransferStreamsCallback abort_cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!active_transfer_.has_value()) {
            return false;
        }
        if (!transfer_id.empty() && active_transfer_->transfer_id != transfer_id) {
            return false;
        }
        abort_tid = active_transfer_->transfer_id;
        abort_cb = abort_transfer_streams_cb_;
        auth_registry_.cancel_transfer(active_transfer_->transfer_id);

        auto sess_it = sessions_.find(active_transfer_->session_id);
        if (sess_it != sessions_.end() && sess_it->second->auth_stage == AuthStage::Authenticated) {
            const std::int64_t seq = sess_it->second->next_outbound_seq++;
            send_to_session_locked(
                *sess_it->second,
                clipqs::protocol::make_transfer_cancel(
                    clipqs::security::generate_uuid_v4(),
                    seq,
                    active_transfer_->transfer_id,
                    "Cancelled on Windows"));
        }

        finalize_terminal_transfer_locked(
            *active_transfer_,
            clipqs::protocol::TransferState::Cancelled,
            "ERR_CANCELLED",
            "Cancelled by desktop user");
    }
    if (!abort_tid.empty() && abort_cb) {
        abort_cb(abort_tid);
    }
    return true;
}

bool TransferCoordinator::select_and_apply_item(std::string_view transfer_id, std::string_view item_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!active_transfer_.has_value() ||
        active_transfer_->transfer_id != transfer_id ||
        active_transfer_->state != clipqs::protocol::TransferState::AwaitingSelection) {
        return false;
    }
    auto it = std::find_if(
        active_transfer_->items.begin(),
        active_transfer_->items.end(),
        [&](const ActiveItemState& item) { return item.meta.item_id == item_id; });
    if (it == active_transfer_->items.end()) {
        return false;
    }

    active_transfer_->state = clipqs::protocol::TransferState::Applying;
    send_transfer_status_to_session_locked(active_transfer_->session_id, *active_transfer_);

    clipqs::clipboard::ClipboardApplyResult apply_res;
    if (it->meta.kind == clipqs::protocol::ItemKind::Text) {
        if (it->meta.payload_transport == clipqs::protocol::PayloadTransport::WssInline) {
            apply_res = clipboard_bridge_.apply_text(it->inline_text_utf8);
        } else {
            apply_res = clipboard_bridge_.apply_text_file(it->staged_file_path);
        }
    } else {
        apply_res = clipboard_bridge_.apply_encoded_image_file(
            it->staged_file_path,
            it->meta.mime_type);
    }

    if (apply_res.ok) {
        finalize_terminal_transfer_locked(
            *active_transfer_,
            clipqs::protocol::TransferState::Completed,
            {},
            {},
            it->meta.item_id);
        return true;
    }

    finalize_terminal_transfer_locked(
        *active_transfer_,
        clipqs::protocol::TransferState::Failed,
        apply_res.error_code,
        apply_res.error_message);
    return false;
}

bool TransferCoordinator::reject_awaiting_transfer(std::string_view transfer_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!active_transfer_.has_value() ||
        active_transfer_->transfer_id != transfer_id ||
        active_transfer_->state != clipqs::protocol::TransferState::AwaitingSelection) {
        return false;
    }
    finalize_terminal_transfer_locked(
        *active_transfer_,
        clipqs::protocol::TransferState::Cancelled,
        "ERR_CANCELLED",
        "Declined by desktop user");
    return true;
}

bool TransferCoordinator::get_staged_item_preview_for_ui(
    std::string_view transfer_id,
    std::string_view item_id,
    std::string& out_text_utf8,
    std::vector<std::uint8_t>& out_image_bytes,
    std::string& out_mime_type) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!active_transfer_.has_value() || active_transfer_->transfer_id != transfer_id) {
        return false;
    }
    for (const auto& item : active_transfer_->items) {
        if (item.meta.item_id == item_id) {
            out_mime_type = item.meta.mime_type;
            if (item.meta.kind == clipqs::protocol::ItemKind::Text) {
                if (!item.inline_text_utf8.empty()) {
                    out_text_utf8 = item.inline_text_utf8.substr(0, 512);
                    return true;
                }
                std::vector<std::uint8_t> prefix;
                std::uint64_t total = 0;
                std::string err;
                if (temp_storage_.read_file_prefix(item.staged_file_path, 512, prefix, total, err)) {
                    out_text_utf8.assign(reinterpret_cast<const char*>(prefix.data()), prefix.size());
                    return true;
                }
            } else {
                std::string err;
                return temp_storage_.read_file_bounded(
                    item.staged_file_path,
                    limits_.max_image_encoded_bytes,
                    out_image_bytes,
                    err);
            }
        }
    }
    return false;
}

HttpsUploadHandle TransferCoordinator::begin_https_upload(
    std::string_view transfer_id,
    std::string_view item_id,
    std::string_view device_id,
    std::string_view bearer_token,
    std::uint64_t content_length) {
    HttpsUploadHandle handle;
    const auto auth = auth_registry_.begin_item_request(
        clipqs::security::HttpRouteMethod::Put,
        transfer_id,
        item_id,
        device_id,
        bearer_token,
        trust_store_);
    if (!auth.ok) {
        handle.http_status = auth.http_status;
        handle.error_code = auth.error_code;
        handle.error_message = auth.error_message;
        return handle;
    }

    if (content_length != auth.expected_size_bytes) {
        auth_registry_.finish_item_request(transfer_id, item_id, false);
        handle.http_status = 400;
        handle.error_code = "ERR_SIZE_MISMATCH";
        handle.error_message = "Content-Length does not match offered item sizeBytes";
        return handle;
    }

    std::string store_err;
    auto writer = temp_storage_.create_writer(
        transfer_id,
        item_id,
        auth.expected_size_bytes,
        store_err);
    if (!writer) {
        auth_registry_.finish_item_request(transfer_id, item_id, false);
        handle.http_status = 500;
        handle.error_code = "ERR_INTERNAL";
        handle.error_message = store_err;
        return handle;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (!active_transfer_.has_value() || active_transfer_->transfer_id != transfer_id) {
        writer->abort();
        auth_registry_.finish_item_request(transfer_id, item_id, false);
        handle.http_status = 409;
        handle.error_code = "ERR_CANCELLED";
        handle.error_message = "Transfer no longer active";
        return handle;
    }

    active_transfer_->state = clipqs::protocol::TransferState::Transferring;
    handle.ok = true;
    handle.http_status = 200;
    handle.transfer_id = std::string(transfer_id);
    handle.item_id = std::string(item_id);
    handle.device_id = std::string(device_id);
    handle.expected_sha256 = auth.expected_sha256;
    handle.expected_size_bytes = auth.expected_size_bytes;
    handle.mime_type = auth.mime_type;
    for (const auto& item : active_transfer_->items) {
        if (item.meta.item_id == item_id) {
            handle.kind = item.meta.kind;
            break;
        }
    }
    handle.writer = std::move(writer);
    if (callbacks_.on_transfer_updated) {
        callbacks_.on_transfer_updated(make_snapshot_locked(*active_transfer_));
    }
    return handle;
}

bool TransferCoordinator::complete_https_upload(
    std::string_view transfer_id,
    std::string_view item_id,
    std::unique_ptr<clipqs::clipboard::TempItemWriter> writer,
    int& out_http_status,
    std::string& out_error_code,
    std::string& out_error_message) {
    if (!writer) {
        auth_registry_.finish_item_request(transfer_id, item_id, false);
        out_http_status = 500;
        out_error_code = "ERR_INTERNAL";
        out_error_message = "Missing temp writer";
        return false;
    }

    std::uint64_t actual_size = 0;
    std::string actual_sha256;
    std::string finish_err;
    if (!writer->finish(actual_size, actual_sha256, finish_err)) {
        writer.reset();
        auth_registry_.finish_item_request(transfer_id, item_id, false);
        out_http_status = 400;
        out_error_code = "ERR_SIZE_MISMATCH";
        out_error_message = finish_err;
        std::lock_guard<std::mutex> lock(mutex_);
        if (active_transfer_.has_value() && active_transfer_->transfer_id == transfer_id &&
            !is_terminal_state(active_transfer_->state)) {
            finalize_terminal_transfer_locked(
                *active_transfer_,
                clipqs::protocol::TransferState::IntegrityFailed,
                out_error_code,
                out_error_message);
        } else {
            temp_storage_.cleanup_transfer(transfer_id);
        }
        return false;
    }

    std::filesystem::path item_path;
    std::string path_err;
    if (!temp_storage_.resolve_item_path(transfer_id, item_id, item_path, path_err)) {
        auth_registry_.finish_item_request(transfer_id, item_id, false);
        out_http_status = 400;
        out_error_code = "ERR_MALFORMED_MESSAGE";
        out_error_message = path_err;
        return false;
    }

    // Lookup expected metadata safely before releasing lock for image header inspection.
    std::uint64_t expected_size = 0;
    std::string expected_sha256;
    std::string mime_type;
    clipqs::protocol::ItemKind kind = clipqs::protocol::ItemKind::Text;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!active_transfer_.has_value() || active_transfer_->transfer_id != transfer_id) {
            auth_registry_.finish_item_request(transfer_id, item_id, false);
            temp_storage_.cleanup_transfer(transfer_id);
            out_http_status = 409;
            out_error_code = "ERR_CANCELLED";
            out_error_message = "Transfer cancelled before upload finished";
            return false;
        }
        for (const auto& item : active_transfer_->items) {
            if (item.meta.item_id == item_id) {
                expected_size = item.meta.size_bytes;
                expected_sha256 = item.meta.sha256;
                mime_type = item.meta.mime_type;
                kind = item.meta.kind;
                break;
            }
        }
    }

    if (actual_size != expected_size) {
        auth_registry_.finish_item_request(transfer_id, item_id, false);
        out_http_status = 422;
        out_error_code = "ERR_SIZE_MISMATCH";
        out_error_message = "Uploaded byte count differs from sizeBytes";
        std::lock_guard<std::mutex> lock(mutex_);
        if (active_transfer_.has_value() && active_transfer_->transfer_id == transfer_id) {
            finalize_terminal_transfer_locked(
                *active_transfer_,
                clipqs::protocol::TransferState::IntegrityFailed,
                out_error_code,
                out_error_message);
        }
        return false;
    }

    if (!clipqs::security::constant_time_equal_str(actual_sha256, expected_sha256)) {
        auth_registry_.finish_item_request(transfer_id, item_id, false);
        out_http_status = 422;
        out_error_code = "ERR_HASH_MISMATCH";
        out_error_message = "Uploaded SHA-256 differs from declared digest";
        std::lock_guard<std::mutex> lock(mutex_);
        if (active_transfer_.has_value() && active_transfer_->transfer_id == transfer_id) {
            finalize_terminal_transfer_locked(
                *active_transfer_,
                clipqs::protocol::TransferState::IntegrityFailed,
                out_error_code,
                out_error_message);
        }
        return false;
    }

    if (kind == clipqs::protocol::ItemKind::Image) {
        std::string img_err_code;
        std::string img_err_msg;
        if (!clipboard_bridge_.validate_image_header_file(item_path, mime_type, img_err_code, img_err_msg)) {
            auth_registry_.finish_item_request(transfer_id, item_id, false);
            out_http_status = 422;
            out_error_code = img_err_code;
            out_error_message = img_err_msg;
            std::lock_guard<std::mutex> lock(mutex_);
            if (active_transfer_.has_value() && active_transfer_->transfer_id == transfer_id) {
                finalize_terminal_transfer_locked(
                    *active_transfer_,
                    clipqs::protocol::TransferState::IntegrityFailed,
                    out_error_code,
                    out_error_message);
            }
            return false;
        }
    }

    auth_registry_.finish_item_request(transfer_id, item_id, true);

    std::lock_guard<std::mutex> lock(mutex_);
    if (!active_transfer_.has_value() || active_transfer_->transfer_id != transfer_id) {
        temp_storage_.cleanup_transfer(transfer_id);
        out_http_status = 409;
        out_error_code = "ERR_CANCELLED";
        out_error_message = "Transfer cancelled";
        return false;
    }

    for (auto& item : active_transfer_->items) {
        if (item.meta.item_id == item_id) {
            item.staged_file_path = item_path;
            item.bytes_transferred = actual_size;
            item.received = true;
            item.verified = true;
            break;
        }
    }

    finish_incoming_items_check_locked(nullptr);
    out_http_status = 200;
    return true;
}

HttpsDownloadHandle TransferCoordinator::begin_https_download(
    std::string_view transfer_id,
    std::string_view item_id,
    std::string_view device_id,
    std::string_view bearer_token) {
    HttpsDownloadHandle handle;
    const auto auth = auth_registry_.begin_item_request(
        clipqs::security::HttpRouteMethod::Get,
        transfer_id,
        item_id,
        device_id,
        bearer_token,
        trust_store_);
    if (!auth.ok) {
        handle.http_status = auth.http_status;
        handle.error_code = auth.error_code;
        handle.error_message = auth.error_message;
        return handle;
    }

    std::filesystem::path resolved;
    std::string err;
    if (!temp_storage_.resolve_item_path(transfer_id, item_id, resolved, err) ||
        !std::filesystem::exists(resolved)) {
        auth_registry_.finish_item_request(transfer_id, item_id, false);
        handle.http_status = 404;
        handle.error_code = "ERR_INTERNAL";
        handle.error_message = "Staged download file not found";
        return handle;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (active_transfer_.has_value() && active_transfer_->transfer_id == transfer_id) {
        active_transfer_->state = clipqs::protocol::TransferState::Transferring;
        if (callbacks_.on_transfer_updated) {
            callbacks_.on_transfer_updated(make_snapshot_locked(*active_transfer_));
        }
    }

    handle.ok = true;
    handle.http_status = 200;
    handle.file_path = resolved;
    handle.size_bytes = auth.expected_size_bytes;
    handle.mime_type = auth.mime_type;
    handle.sha256_hex = auth.expected_sha256;
    return handle;
}

void TransferCoordinator::finish_https_download(
    std::string_view transfer_id,
    std::string_view item_id,
    bool succeeded) {
    auth_registry_.finish_item_request(transfer_id, item_id, succeeded);
    std::lock_guard<std::mutex> lock(mutex_);
    if (succeeded && active_transfer_.has_value() && active_transfer_->transfer_id == transfer_id) {
        for (auto& item : active_transfer_->items) {
            if (item.meta.item_id == item_id) {
                item.bytes_transferred = item.meta.size_bytes;
                item.received = true;
                item.verified = true;
                break;
            }
        }
        if (callbacks_.on_transfer_updated) {
            callbacks_.on_transfer_updated(make_snapshot_locked(*active_transfer_));
        }
    }
}

bool TransferCoordinator::handle_http_delete_transfer(
    std::string_view transfer_id,
    std::string_view device_id,
    std::string_view bearer_token,
    std::string& out_error_code,
    std::string& out_error_message) {
    if (!auth_registry_.authorize_delete(
            transfer_id,
            device_id,
            bearer_token,
            trust_store_,
            out_error_code,
            out_error_message)) {
        return false;
    }

    AbortTransferStreamsCallback abort_cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        abort_cb = abort_transfer_streams_cb_;
        auth_registry_.cancel_transfer(transfer_id);
        if (active_transfer_.has_value() && active_transfer_->transfer_id == transfer_id) {
            finalize_terminal_transfer_locked(
                *active_transfer_,
                clipqs::protocol::TransferState::Cancelled,
                "ERR_CANCELLED",
                "Transfer deleted via HTTPS");
        } else {
            auth_registry_.remove_transfer(transfer_id);
            temp_storage_.cleanup_transfer(transfer_id);
        }
    }
    if (abort_cb) {
        abort_cb(transfer_id);
    }
    return true;
}

bool TransferCoordinator::revoke_device_and_disconnect(
    std::string_view device_id,
    std::string& out_error) {
    if (!trust_store_.revoke_device(device_id, out_error)) {
        return false;
    }
    auth_registry_.revoke_device_grants(device_id);

    std::vector<std::shared_ptr<WssSessionState>> to_close;
    std::function<void(std::optional<PeerSessionInfo>)> on_peer_cb;
    AbortDeviceStreamsCallback abort_dev_cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        abort_dev_cb = abort_device_streams_cb_;
        if (active_transfer_.has_value() && active_transfer_->device_id == device_id &&
            !is_terminal_state(active_transfer_->state)) {
            finalize_terminal_transfer_locked(
                *active_transfer_,
                clipqs::protocol::TransferState::Cancelled,
                "ERR_UNAUTHORIZED",
                "Device trust revoked");
        }
        for (const auto& [sid, sess] : sessions_) {
            if (sess->device_id == device_id) {
                to_close.push_back(sess);
            }
        }
        record_audit_locked("security", "device_revoked", {}, device_id);
        on_peer_cb = callbacks_.on_peer_changed;
    }

    if (abort_dev_cb) {
        abort_dev_cb(device_id);
    }
    for (auto& sess : to_close) {
        if (sess->sink.close_socket) {
            sess->sink.close_socket("Device revoked");
        }
    }
    if (on_peer_cb) {
        on_peer_cb(active_peer());
    }
    return true;
}

void TransferCoordinator::tick_timeouts() {
    auth_registry_.purge_expired();
    const std::int64_t now = clipqs::security::now_unix_ms();
    std::string expired_tid;
    AbortTransferStreamsCallback abort_cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (active_transfer_.has_value() &&
            !is_terminal_state(active_transfer_->state) &&
            now > active_transfer_->expires_at_ms) {
            expired_tid = active_transfer_->transfer_id;
            abort_cb = abort_transfer_streams_cb_;
            auth_registry_.cancel_transfer(active_transfer_->transfer_id);
            finalize_terminal_transfer_locked(
                *active_transfer_,
                clipqs::protocol::TransferState::Expired,
                "ERR_EXPIRED",
                "Transfer TTL expired");
        }
    }
    if (!expired_tid.empty() && abort_cb) {
        abort_cb(expired_tid);
    }
}

std::optional<PeerSessionInfo> TransferCoordinator::active_peer() const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sessions_.find(active_authenticated_session_id_);
    if (it == sessions_.end() || it->second->auth_stage != AuthStage::Authenticated) {
        return std::nullopt;
    }
    return PeerSessionInfo{
        it->second->session_id,
        it->second->device_id,
        it->second->device_name,
        true,
        it->second->connected_at_ms};
}

std::optional<TransferSnapshot> TransferCoordinator::active_or_last_transfer() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (active_transfer_.has_value()) {
        return make_snapshot_locked(*active_transfer_);
    }
    return last_transfer_snapshot_;
}

std::vector<AuditLogEntry> TransferCoordinator::recent_audit_logs() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::vector<AuditLogEntry>(audit_logs_.begin(), audit_logs_.end());
}

}  // namespace clipqs::transfer
