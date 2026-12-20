#include "ui/app_controller.hpp"

#include "app_version.h"
#include "discovery/network_utils.hpp"
#include "protocol/protocol_codec.hpp"
#include "ui/win_ui_helpers.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <thread>

namespace clipqs::ui {
namespace {

constexpr wchar_t kAutoStartRegKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kAutoStartValueName[] = L"ClipboardQuickSend";

std::wstring current_exe_path_wide() {
    wchar_t buf[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        return {};
    }
    return std::wstring(buf, n);
}

}  // namespace

AppController::AppController(std::filesystem::path data_dir)
    : trust_store_(std::move(data_dir)),
      clipboard_bridge_(),
      temp_storage_(trust_store_.data_dir() / "temp_transfers"),
      coordinator_(trust_store_, auth_registry_, clipboard_bridge_, temp_storage_) {}

AppController::~AppController() {
    shutdown();
}

void AppController::attach_ui_hwnd(HWND ui_hwnd) {
    std::lock_guard<std::mutex> lock(ui_mutex_);
    ui_hwnd_ = ui_hwnd;
}

bool AppController::initialize(HWND ui_hwnd, std::string& out_error) {
    attach_ui_hwnd(ui_hwnd);
    temp_storage_.purge_all();
    clipqs::update::cleanup_stale_update_files();

    clipqs::security::ServerIdentity identity;
    if (!trust_store_.load_or_create_identity("", identity, out_error)) {
        return false;
    }
    if (!trust_store_.load_devices(out_error)) {
        return false;
    }

    const auto settings = trust_store_.load_settings();
    clipqs::transport::TlsServerConfig srv_cfg;
    srv_cfg.bind_address = "0.0.0.0";
    srv_cfg.port = settings.configured_port;
    srv_cfg.allow_ephemeral_fallback = settings.auto_port_fallback;
    srv_cfg.io_threads = 3;
    tls_server_ = std::make_unique<clipqs::transport::TlsServer>(trust_store_, coordinator_, srv_cfg);

    clipqs::transfer::UiEventCallbacks cbs;
    cbs.on_peer_changed = [this](std::optional<clipqs::transfer::PeerSessionInfo> peer) {
        if (shutting_down_.load()) {
            return;
        }
        HWND target = nullptr;
        {
            std::lock_guard<std::mutex> lock(ui_mutex_);
            pending_peer_ = std::move(peer);
            has_pending_peer_ = true;
            target = ui_hwnd_;
        }
        if (target && !shutting_down_.load()) {
            PostMessageW(target, WM_APP_PEER_CHANGED, 0, 0);
        }
    };
    cbs.on_transfer_updated = [this](const clipqs::transfer::TransferSnapshot& snap) {
        if (shutting_down_.load()) {
            return;
        }
        HWND target = nullptr;
        {
            std::lock_guard<std::mutex> lock(ui_mutex_);
            pending_transfer_ = snap;
            target = ui_hwnd_;
        }
        if (target && !shutting_down_.load()) {
            PostMessageW(target, WM_APP_TRANSFER_UPDATED, 0, 0);
        }
    };
    cbs.on_selection_required = [this](const clipqs::transfer::TransferSnapshot& snap) {
        if (shutting_down_.load()) {
            return;
        }
        HWND target = nullptr;
        {
            std::lock_guard<std::mutex> lock(ui_mutex_);
            pending_selection_ = snap;
            target = ui_hwnd_;
        }
        if (target && !shutting_down_.load()) {
            PostMessageW(target, WM_APP_SELECTION_REQUIRED, 0, 0);
        }
    };
    coordinator_.set_callbacks(std::move(cbs));

    tls_server_->set_pairing_approval_callback(
        [this](std::string_view dev_id, std::string_view dev_name) -> bool {
            return request_pairing_approval_on_ui(dev_id, dev_name);
        });
    tls_server_->set_pairing_completed_callback([this](bool accepted, std::string_view) {
        if (shutting_down_.load()) {
            return;
        }
        HWND target = nullptr;
        {
            std::lock_guard<std::mutex> lock(ui_mutex_);
            target = ui_hwnd_;
        }
        if (target && !shutting_down_.load()) {
            PostMessageW(target, WM_APP_PAIR_COMPLETED, accepted ? 1 : 0, 0);
        }
    });

    if (!tls_server_->start(out_error)) {
        return false;
    }

    const auto ips = clipqs::discovery::preferred_lan_ips(4);
    clipqs::discovery::MdnsServiceInfo mdns_info;
    mdns_info.server_id = identity.server_id;
    mdns_info.server_name = identity.server_name;
    mdns_info.server_host = identity.server_host;
    mdns_info.cert_sha256_prefix = identity.cert_sha256_hex.substr(0, 16);
    mdns_info.primary_ipv4 = ips.empty() ? std::string{} : ips.front();
    mdns_info.port = tls_server_->bound_port();
    std::string mdns_err;
    mdns_.start(mdns_info, mdns_err);  // Best effort: manual IP / QR remains available if mDNS blocked.
    return true;
}

void AppController::shutdown() {
    if (shutting_down_.exchange(true)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(ui_mutex_);
        if (pending_pairing_prompt_) {
            try {
                pending_pairing_prompt_->decision.set_value(false);
            } catch (...) {
            }
            pending_pairing_prompt_.reset();
        }
        ui_hwnd_ = nullptr;
    }
    update_cancel_flag_.store(true);
    {
        std::lock_guard<std::mutex> ulock(update_mutex_);
        update_dlg_hwnd_ = nullptr;
    }
    trust_store_.cancel_pairing();
    mdns_.stop();
    coordinator_.set_callbacks({});
    if (tls_server_) {
        tls_server_->stop();
        tls_server_.reset();
    }
    std::thread u_thread;
    {
        std::lock_guard<std::mutex> ulock(update_mutex_);
        if (update_thread_.joinable()) {
            u_thread = std::move(update_thread_);
        }
    }
    if (u_thread.joinable()) {
        u_thread.join();
    }
    std::vector<SendWorker> workers;
    {
        std::lock_guard<std::mutex> lock(send_workers_mutex_);
        workers = std::move(send_workers_);
    }
    for (auto& w : workers) {
        if (w.thread.joinable()) {
            w.thread.join();
        }
    }
    temp_storage_.purge_all();
}

bool AppController::request_pairing_approval_on_ui(
    std::string_view client_device_id,
    std::string_view client_name) {
    if (shutting_down_.load()) {
        return false;
    }
    auto prompt = std::make_shared<PendingPairingPrompt>();
    prompt->client_device_id = std::string(client_device_id);
    prompt->client_name = std::string(client_name);
    auto fut = prompt->decision.get_future();

    HWND target = nullptr;
    {
        std::lock_guard<std::mutex> lock(ui_mutex_);
        target = ui_hwnd_;
        pending_pairing_prompt_ = prompt;
    }
    if (!target) {
        return false;
    }
    PostMessageW(target, WM_APP_PAIR_APPROVAL_REQ, 0, 0);
    if (fut.wait_for(std::chrono::seconds(60)) != std::future_status::ready) {
        return false;
    }
    return fut.get();
}

std::string AppController::start_new_pairing_session_json(
    std::string& out_pairing_token,
    std::int64_t& out_expires_at_ms,
    std::vector<std::string>& out_endpoints) {
    const auto id_opt = trust_store_.get_identity();
    if (!id_opt.has_value()) {
        return {};
    }
    const auto session = trust_store_.begin_pairing(
        clipqs::protocol::ProtocolLimits{}.pairing_ttl_seconds);
    out_pairing_token = session.pairing_token;
    out_expires_at_ms = session.expires_at_ms;
    out_endpoints = clipqs::discovery::preferred_lan_ips(4);

    clipqs::protocol::QrPairingPayload qr;
    qr.v = clipqs::protocol::kProtocolVersion;
    qr.service = "clipqs";
    qr.server_id = id_opt->server_id;
    qr.server_name = id_opt->server_name;
    qr.server_host = id_opt->server_host;
    qr.endpoints = out_endpoints;
    qr.port = bound_port();
    qr.cert_sha256 = id_opt->cert_sha256_hex;
    qr.spki_sha256 = id_opt->spki_sha256_base64;
    qr.pairing_token = session.pairing_token;
    qr.expires_at_ms = session.expires_at_ms;
    return clipqs::protocol::make_qr_pairing_json(qr).dump();
}

void AppController::cancel_pairing_session() {
    trust_store_.cancel_pairing();
}

bool AppController::is_autostart_enabled() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kAutoStartRegKey, 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return false;
    }
    DWORD size = 0;
    const LONG rc = RegQueryValueExW(key, kAutoStartValueName, nullptr, nullptr, nullptr, &size);
    RegCloseKey(key);
    return rc == ERROR_SUCCESS && size > 0;
}

bool AppController::set_autostart_enabled(bool enabled, std::string& out_error) {
    HKEY key = nullptr;
    const LONG open_rc = RegCreateKeyExW(
        HKEY_CURRENT_USER,
        kAutoStartRegKey,
        0,
        nullptr,
        0,
        KEY_SET_VALUE | KEY_QUERY_VALUE,
        nullptr,
        &key,
        nullptr);
    if (open_rc != ERROR_SUCCESS) {
        out_error = "Failed to open HKCU Run key";
        return false;
    }

    if (!enabled) {
        const LONG del_rc = RegDeleteValueW(key, kAutoStartValueName);
        RegCloseKey(key);
        if (del_rc != ERROR_SUCCESS && del_rc != ERROR_FILE_NOT_FOUND) {
            out_error = "Failed deleting AutoStart entry";
            return false;
        }
        return true;
    }

    const std::wstring exe = current_exe_path_wide();
    if (exe.empty()) {
        RegCloseKey(key);
        out_error = "Failed resolving executable path";
        return false;
    }
    const std::wstring cmd = L"\"" + exe + L"\" --minimized";
    const DWORD bytes = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
    const LONG set_rc = RegSetValueExW(
        key,
        kAutoStartValueName,
        0,
        REG_SZ,
        reinterpret_cast<const BYTE*>(cmd.c_str()),
        bytes);
    RegCloseKey(key);
    if (set_rc != ERROR_SUCCESS) {
        out_error = "Failed writing AutoStart value";
        return false;
    }
    return true;
}

clipqs::security::AppSettings AppController::get_settings() const {
    auto s = trust_store_.load_settings();
    s.start_with_windows = is_autostart_enabled();
    return s;
}

bool AppController::apply_settings(const clipqs::security::AppSettings& settings, std::string& out_error) {
    if (!set_autostart_enabled(settings.start_with_windows, out_error)) {
        return false;
    }
    auto merged = settings;
    merged.last_update_check_ms = trust_store_.load_settings().last_update_check_ms;
    return trust_store_.save_settings(merged, out_error);
}

void AppController::trigger_send_from_windows(std::string direct_text) {
    if (shutting_down_.load()) {
        return;
    }
    if (direct_text.size() > clipqs::protocol::ProtocolLimits{}.max_text_utf8_bytes) {
        clipqs::transfer::TransferSnapshot err_snap;
        err_snap.direction = clipqs::protocol::Direction::WindowsToAndroid;
        err_snap.state = clipqs::protocol::TransferState::Failed;
        err_snap.error_code = "ERR_PAYLOAD_TOO_LARGE";
        err_snap.error_message = "Văn bản vượt quá giới hạn 8 MiB.";
        HWND target = nullptr;
        {
            std::lock_guard<std::mutex> lock(ui_mutex_);
            pending_transfer_ = err_snap;
            target = ui_hwnd_;
        }
        if (target && !shutting_down_.load()) {
            PostMessageW(target, WM_APP_TRANSFER_UPDATED, 0, 0);
        }
        return;
    }
    std::lock_guard<std::mutex> wlock(send_workers_mutex_);
    for (auto it = send_workers_.begin(); it != send_workers_.end();) {
        if (it->done && it->done->load(std::memory_order_acquire)) {
            if (it->thread.joinable()) {
                it->thread.join();
            }
            it = send_workers_.erase(it);
        } else {
            ++it;
        }
    }
    if (!send_workers_.empty()) {
        // One foreground send worker active at a time.
        return;
    }
    auto done = std::make_shared<std::atomic<bool>>(false);
    send_workers_.push_back(SendWorker{
        std::thread([this, done, text = std::move(direct_text)]() {
            if (!shutting_down_.load()) {
                clipqs::transfer::TransferSnapshot snap;
                bool ready = true;
                if (!text.empty()) {
                    const auto apply_res = clipboard_bridge_.apply_text(text);
                    if (!apply_res.ok) {
                        ready = false;
                        snap.direction = clipqs::protocol::Direction::WindowsToAndroid;
                        snap.state = clipqs::protocol::TransferState::Failed;
                        snap.error_code = apply_res.error_code;
                        snap.error_message = apply_res.error_message.empty()
                                                 ? "Không thể chép văn bản vào Clipboard Windows."
                                                 : apply_res.error_message;
                    }
                }
                if (ready) {
                    snap = coordinator_.start_send_from_windows_clipboard();
                }
                HWND target = nullptr;
                {
                    std::lock_guard<std::mutex> lock(ui_mutex_);
                    pending_transfer_ = snap;
                    target = ui_hwnd_;
                }
                if (target && !shutting_down_.load()) {
                    PostMessageW(target, WM_APP_TRANSFER_UPDATED, 0, 0);
                }
            }
            done->store(true, std::memory_order_release);
        }),
        done});
}

void AppController::cancel_active_transfer() {
    coordinator_.cancel_active_transfer();
}

void AppController::set_update_ui_hwnd(HWND dlg_hwnd) {
    std::lock_guard<std::mutex> lock(update_mutex_);
    update_dlg_hwnd_ = dlg_hwnd;
}

void AppController::post_update_state_changed() {
    if (shutting_down_.load()) {
        return;
    }
    HWND main_target = nullptr;
    HWND dlg_target = nullptr;
    {
        std::lock_guard<std::mutex> lock(ui_mutex_);
        main_target = ui_hwnd_;
    }
    {
        std::lock_guard<std::mutex> ulock(update_mutex_);
        dlg_target = update_dlg_hwnd_;
    }
    if (main_target && !shutting_down_.load()) {
        PostMessageW(main_target, WM_APP_UPDATE_STATE_CHANGED, 0, 0);
    }
    if (dlg_target && !shutting_down_.load()) {
        PostMessageW(dlg_target, WM_APP_UPDATE_STATE_CHANGED, 0, 0);
    }
}

void AppController::reap_finished_update_thread() {
    std::thread old_thread;
    {
        std::lock_guard<std::mutex> ulock(update_mutex_);
        if (!update_worker_active_.load(std::memory_order_acquire) && update_thread_.joinable()) {
            old_thread = std::move(update_thread_);
        }
    }
    if (old_thread.joinable()) {
        old_thread.join();
    }
}

void AppController::maybe_auto_check_updates() {
    const auto cfg = trust_store_.load_settings();
    if (!cfg.auto_check_updates) {
        return;
    }
    if (!clipqs::update::is_cooldown_elapsed(clipqs::security::now_unix_ms(), cfg.last_update_check_ms)) {
        return;
    }
    start_update_check_worker(false);
}

void AppController::trigger_manual_update_check() {
    start_update_check_worker(true);
}

void AppController::start_update_check_worker(bool manual) {
    if (shutting_down_.load()) {
        return;
    }
    reap_finished_update_thread();
    bool expected = false;
    if (!update_worker_active_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    update_cancel_flag_.store(false);
    {
        std::lock_guard<std::mutex> ulock(update_mutex_);
        update_state_.phase = UpdateUiPhase::Checking;
        update_state_.progress_pct = 0;
        if (manual) {
            update_state_.status_message = "Đang kiểm tra bản cập nhật mới…";
        }
    }
    if (manual) {
        post_update_state_changed();
    }

    std::thread worker([this, manual]() {
        const auto res = clipqs::update::check_for_update(CLIPQS_VERSION_STR, update_cancel_flag_);
        if (!shutting_down_.load()) {
            const auto now_ms = clipqs::security::now_unix_ms();
            std::lock_guard<std::mutex> ulock(update_mutex_);
            if (res.status == clipqs::update::UpdateCheckStatus::UpdateAvailable && res.info.has_value()) {
                auto cfg = trust_store_.load_settings();
                cfg.last_update_check_ms = now_ms;
                std::string err;
                trust_store_.save_settings(cfg, err);
                update_state_.phase = UpdateUiPhase::Available;
                update_state_.available_info = res.info;
                update_state_.installer_path.clear();
                update_state_.installer_launched = false;
                update_state_.status_message =
                    "Hiện tại: v" + std::string(CLIPQS_VERSION_STR) +
                    " → Mới: v" + res.info->version +
                    " (" + format_byte_size(res.info->size_bytes) + ")";
                if (!res.info->notes.empty()) {
                    update_state_.status_message += "\r\n" + res.info->notes;
                }
            } else if (res.status == clipqs::update::UpdateCheckStatus::UpToDate) {
                auto cfg = trust_store_.load_settings();
                cfg.last_update_check_ms = now_ms;
                std::string err;
                trust_store_.save_settings(cfg, err);
                update_state_.phase = UpdateUiPhase::UpToDate;
                update_state_.available_info.reset();
                update_state_.installer_path.clear();
                update_state_.installer_launched = false;
                update_state_.status_message = res.message;
            } else {
                // Auto-check fails silently with zero nag/error banner.
                if (manual) {
                    update_state_.phase = update_state_.available_info.has_value()
                                              ? UpdateUiPhase::Available
                                              : UpdateUiPhase::Error;
                    update_state_.status_message = res.message;
                } else {
                    update_state_.phase = update_state_.available_info.has_value()
                                              ? UpdateUiPhase::Available
                                              : UpdateUiPhase::Idle;
                }
            }
        }
        update_worker_active_.store(false, std::memory_order_release);
        post_update_state_changed();
    });
    std::lock_guard<std::mutex> ulock(update_mutex_);
    update_thread_ = std::move(worker);
}

void AppController::start_update_download() {
    if (shutting_down_.load()) {
        return;
    }
    std::optional<clipqs::update::WindowsUpdateInfo> target_info;
    {
        std::lock_guard<std::mutex> ulock(update_mutex_);
        target_info = update_state_.available_info;
    }
    if (!target_info.has_value()) {
        trigger_manual_update_check();
        return;
    }
    reap_finished_update_thread();
    bool expected = false;
    if (!update_worker_active_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    update_cancel_flag_.store(false);
    {
        std::lock_guard<std::mutex> ulock(update_mutex_);
        update_state_.phase = UpdateUiPhase::Downloading;
        update_state_.progress_pct = 0;
        update_state_.installer_path.clear();
        update_state_.installer_launched = false;
        update_state_.status_message = "Đang tải v" + target_info->version + "… (0%)";
    }
    post_update_state_changed();

    std::thread worker([this, info = *target_info]() {
        const auto dl = clipqs::update::download_and_verify_installer(
            info,
            [this, ver = info.version](int pct) {
                if (shutting_down_.load()) return;
                {
                    std::lock_guard<std::mutex> ulock(update_mutex_);
                    update_state_.progress_pct = pct;
                    update_state_.status_message = "Đang tải v" + ver + "… (" + std::to_string(pct) + "%)";
                }
                post_update_state_changed();
            },
            update_cancel_flag_);
        if (!shutting_down_.load()) {
            std::lock_guard<std::mutex> ulock(update_mutex_);
            if (dl.status == clipqs::update::UpdateDownloadStatus::Verified) {
                update_state_.phase = UpdateUiPhase::Verified;
                update_state_.progress_pct = 100;
                update_state_.installer_path = dl.installer_path;
                update_state_.installer_launched = false;
                update_state_.status_message = "Đã xác minh SHA-256 — đang khởi chạy bộ cài đặt…";
            } else if (dl.status == clipqs::update::UpdateDownloadStatus::Cancelled) {
                update_state_.phase = UpdateUiPhase::Available;
                update_state_.progress_pct = 0;
                update_state_.status_message = dl.message;
            } else {
                update_state_.phase = UpdateUiPhase::Error;
                update_state_.progress_pct = 0;
                update_state_.status_message = dl.message;
            }
        }
        update_worker_active_.store(false, std::memory_order_release);
        post_update_state_changed();
    });
    std::lock_guard<std::mutex> ulock(update_mutex_);
    update_thread_ = std::move(worker);
}

void AppController::cancel_update_download() {
    update_cancel_flag_.store(true);
}

UpdateUiState AppController::update_state_snapshot() const {
    std::lock_guard<std::mutex> ulock(update_mutex_);
    return update_state_;
}

bool AppController::mark_verified_installer_launched(std::filesystem::path& out_path) {
    std::lock_guard<std::mutex> ulock(update_mutex_);
    if (update_state_.phase != UpdateUiPhase::Verified ||
        update_state_.installer_launched ||
        update_state_.installer_path.empty()) {
        return false;
    }
    update_state_.installer_launched = true;
    out_path = update_state_.installer_path;
    return true;
}

void AppController::adopt_ui_worker(
    std::thread worker,
    std::shared_ptr<std::atomic<bool>> done) {
    if (!worker.joinable()) {
        return;
    }
    std::lock_guard<std::mutex> wlock(send_workers_mutex_);
    for (auto it = send_workers_.begin(); it != send_workers_.end();) {
        if (it->done && it->done->load(std::memory_order_acquire)) {
            if (it->thread.joinable()) {
                it->thread.join();
            }
            it = send_workers_.erase(it);
        } else {
            ++it;
        }
    }
    send_workers_.push_back(SendWorker{std::move(worker), std::move(done)});
}

bool AppController::take_pending_peer(std::optional<clipqs::transfer::PeerSessionInfo>& out_peer) {
    std::lock_guard<std::mutex> lock(ui_mutex_);
    if (!has_pending_peer_) {
        return false;
    }
    has_pending_peer_ = false;
    out_peer = pending_peer_;
    return true;
}

std::optional<clipqs::transfer::TransferSnapshot> AppController::take_pending_transfer() {
    std::lock_guard<std::mutex> lock(ui_mutex_);
    auto out = std::move(pending_transfer_);
    pending_transfer_.reset();
    return out;
}

std::optional<clipqs::transfer::TransferSnapshot> AppController::take_pending_selection() {
    std::lock_guard<std::mutex> lock(ui_mutex_);
    auto out = std::move(pending_selection_);
    pending_selection_.reset();
    return out;
}

std::shared_ptr<PendingPairingPrompt> AppController::take_pending_pairing_prompt() {
    std::lock_guard<std::mutex> lock(ui_mutex_);
    auto out = std::move(pending_pairing_prompt_);
    pending_pairing_prompt_.reset();
    return out;
}

}  // namespace clipqs::ui
