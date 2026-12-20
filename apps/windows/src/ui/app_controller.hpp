#pragma once

#include "clipboard/clipboard_bridge.hpp"
#include "clipboard/temp_transfer_storage.hpp"
#include "discovery/mdns_win.hpp"
#include "protocol/protocol_types.hpp"
#include "security/trust_store.hpp"
#include "transfer/transfer_coordinator.hpp"
#include "transport/tls_server.hpp"
#include "update/update_manager.hpp"

#include <atomic>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace clipqs::ui {

struct PendingPairingPrompt {
    std::string client_device_id;
    std::string client_name;
    std::promise<bool> decision;
};

enum class UpdateUiPhase {
    Idle,
    Checking,
    Available,
    UpToDate,
    Downloading,
    Verified,
    Error
};

struct UpdateUiState {
    UpdateUiPhase phase = UpdateUiPhase::Idle;
    int progress_pct = 0;
    std::optional<clipqs::update::WindowsUpdateInfo> available_info;
    std::string status_message = "Nhấn 'Kiểm tra cập nhật' để kiểm tra bản mới từ GitHub.";
    std::filesystem::path installer_path;
    bool installer_launched = false;
};

class AppController {
public:
    explicit AppController(std::filesystem::path data_dir = {});
    ~AppController();

    AppController(const AppController&) = delete;
    AppController& operator=(const AppController&) = delete;

    bool initialize(HWND ui_hwnd, std::string& out_error);
    void shutdown();

    void attach_ui_hwnd(HWND ui_hwnd);

    clipqs::security::TrustStore& trust_store() { return trust_store_; }
    clipqs::transfer::TransferCoordinator& coordinator() { return coordinator_; }
    clipqs::transport::TlsServer* tls_server() { return tls_server_.get(); }
    clipqs::clipboard::ClipboardBridge& clipboard_bridge() { return clipboard_bridge_; }

    std::uint16_t bound_port() const { return tls_server_ ? tls_server_->bound_port() : 0; }
    std::optional<clipqs::security::ServerIdentity> identity() const {
        return trust_store_.get_identity();
    }

    // Generates fresh 300s (5 min) pairing QR JSON payload + refreshes mDNS advertisement if needed.
    std::string start_new_pairing_session_json(
        std::string& out_pairing_token,
        std::int64_t& out_expires_at_ms,
        std::vector<std::string>& out_endpoints);
    void cancel_pairing_session();

    // Auto-start registry helper (opt-in only, HKCU\Software\Microsoft\Windows\CurrentVersion\Run).
    static bool is_autostart_enabled();
    static bool set_autostart_enabled(bool enabled, std::string& out_error);

    clipqs::security::AppSettings get_settings() const;
    bool apply_settings(const clipqs::security::AppSettings& settings, std::string& out_error);

    // Trigger Windows -> Android transfer asynchronously from UI button (copies direct_text first if non-empty).
    void trigger_send_from_windows(std::string direct_text = {});
    void cancel_active_transfer();

    // Auto-update check & Level 2 verified installer download (isolated WinHTTP).
    void set_update_ui_hwnd(HWND dlg_hwnd);
    void maybe_auto_check_updates();
    void trigger_manual_update_check();
    void start_update_download();
    void cancel_update_download();
    UpdateUiState update_state_snapshot() const;
    bool mark_verified_installer_launched(std::filesystem::path& out_path);

    // Adopts owned UI background workers (e.g. chooser Apply/preview on nonblocking teardown) for cleanup on shutdown.
    void adopt_ui_worker(std::thread worker, std::shared_ptr<std::atomic<bool>> done);

    // Retrieves latest posted UI snapshots safely.
    bool take_pending_peer(std::optional<clipqs::transfer::PeerSessionInfo>& out_peer);
    std::optional<clipqs::transfer::TransferSnapshot> take_pending_transfer();
    std::optional<clipqs::transfer::TransferSnapshot> take_pending_selection();
    std::shared_ptr<PendingPairingPrompt> take_pending_pairing_prompt();

    bool mdns_active() const { return mdns_.is_registered(); }

private:
    bool request_pairing_approval_on_ui(
        std::string_view client_device_id,
        std::string_view client_name);
    void start_update_check_worker(bool manual);
    void post_update_state_changed();
    void reap_finished_update_thread();

    clipqs::security::TrustStore trust_store_;
    clipqs::security::TransferAuthRegistry auth_registry_;
    clipqs::clipboard::ClipboardBridge clipboard_bridge_;
    clipqs::clipboard::TempTransferStorage temp_storage_;

    // Declared BEFORE coordinator_/tls_server_/send_workers_ so ~AppController() destroys
    // coordinator and TlsServer (~WebSocketSession callbacks) before UI mutex/pending state.
    mutable std::mutex ui_mutex_;
    HWND ui_hwnd_ = nullptr;
    std::atomic<bool> shutting_down_{false};
    bool has_pending_peer_ = false;
    std::optional<clipqs::transfer::PeerSessionInfo> pending_peer_;
    std::optional<clipqs::transfer::TransferSnapshot> pending_transfer_;
    std::optional<clipqs::transfer::TransferSnapshot> pending_selection_;
    std::shared_ptr<PendingPairingPrompt> pending_pairing_prompt_;

    clipqs::transfer::TransferCoordinator coordinator_;
    std::unique_ptr<clipqs::transport::TlsServer> tls_server_;
    clipqs::discovery::MdnsAdvertiser mdns_;

    struct SendWorker {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::mutex send_workers_mutex_;
    std::vector<SendWorker> send_workers_;

    mutable std::mutex update_mutex_;
    HWND update_dlg_hwnd_ = nullptr;
    UpdateUiState update_state_;
    std::atomic<bool> update_cancel_flag_{false};
    std::atomic<bool> update_worker_active_{false};
    std::thread update_thread_;
};

}  // namespace clipqs::ui
