#include "clipboard/clipboard_bridge.hpp"
#include "clipboard/temp_transfer_storage.hpp"
#include "discovery/mdns_win.hpp"
#include "discovery/network_utils.hpp"
#include "protocol/protocol_codec.hpp"
#include "protocol/protocol_types.hpp"
#include "security/crypto_win.hpp"
#include "security/trust_store.hpp"
#include "transfer/transfer_coordinator.hpp"
#include "transport/tls_server.hpp"

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/write.hpp>
#include <nlohmann/json.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace asio = boost::asio;
using tcp = asio::ip::tcp;

namespace {

double process_cpu_ms() {
    FILETIME creation{}, exit_t{}, kernel{}, user{};
    if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit_t, &kernel, &user)) {
        return 0.0;
    }
    ULARGE_INTEGER k{}, u{};
    k.LowPart = kernel.dwLowDateTime;
    k.HighPart = kernel.dwHighDateTime;
    u.LowPart = user.dwLowDateTime;
    u.HighPart = user.dwHighDateTime;
    return static_cast<double>(k.QuadPart + u.QuadPart) / 10000.0;
}

double current_rss_mb() {
    PROCESS_MEMORY_COUNTERS_EX pmc = {};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        return 0.0;
    }
    return static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
}

double proc_hwm_rss_mb() {
    PROCESS_MEMORY_COUNTERS_EX pmc = {};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        return 0.0;
    }
    return static_cast<double>(pmc.PeakWorkingSetSize) / (1024.0 * 1024.0);
}

struct TrialSampler {
    std::atomic<bool> quit{false};
    std::atomic<bool> sampling{false};
    std::atomic<double> peak_rss_mb{0.0};
    double cpu0_ms = 0.0;
    std::thread worker;

    TrialSampler() {
        worker = std::thread([this]() {
            while (!quit.load(std::memory_order_acquire)) {
                if (sampling.load(std::memory_order_acquire)) {
                    const double cur = current_rss_mb();
                    double prev = peak_rss_mb.load(std::memory_order_relaxed);
                    while (cur > prev && !peak_rss_mb.compare_exchange_weak(prev, cur, std::memory_order_relaxed)) {}
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                } else {
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
            }
        });
    }

    ~TrialSampler() {
        quit.store(true, std::memory_order_release);
        if (worker.joinable()) {
            worker.join();
        }
    }

    void begin() {
        const double cur = current_rss_mb();
        peak_rss_mb.store(cur, std::memory_order_relaxed);
        cpu0_ms = process_cpu_ms();
        sampling.store(true, std::memory_order_release);
    }

    void end(double& out_cpu_delta_ms, double& out_trial_peak_rss_mb, double& out_proc_hwm_mb) {
        const double cur = current_rss_mb();
        sampling.store(false, std::memory_order_release);
        double prev = peak_rss_mb.load(std::memory_order_relaxed);
        out_trial_peak_rss_mb = (std::max)(prev, cur);
        out_cpu_delta_ms = (std::max)(0.0, process_cpu_ms() - cpu0_ms);
        out_proc_hwm_mb = proc_hwm_rss_mb();
    }
};

}  // namespace

int main(int argc, char** argv) {
    std::uint16_t tls_port = 48721;
    std::uint16_t ctrl_port = 48722;
    bool enable_bench = true;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string_view(argv[i]) == "--tls-port") {
            tls_port = static_cast<std::uint16_t>(std::atoi(argv[++i]));
        } else if (std::string_view(argv[i]) == "--ctrl-port") {
            ctrl_port = static_cast<std::uint16_t>(std::atoi(argv[++i]));
        }
    }

    const auto root = std::filesystem::temp_directory_path() /
                      ("clipqs_lan_harness_" + std::to_string(clipqs::security::now_unix_ms()));
    std::error_code ec;
    std::filesystem::remove_all(root, ec);

    clipqs::security::TrustStore store(root);
    clipqs::security::ServerIdentity identity;
    std::string err;
    if (!store.load_or_create_identity("LAN-TEST-WIN", identity, err)) {
        std::cerr << "Identity error: " << err << "\n";
        return 1;
    }
    store.load_devices(err);

    clipqs::security::TransferAuthRegistry auth_reg;
    clipqs::clipboard::ClipboardBridge clip_bridge;
    clipqs::clipboard::TempTransferStorage temp_storage(root / "temp_transfers");
    clipqs::transfer::TransferCoordinator coord(store, auth_reg, clip_bridge, temp_storage);

    std::mutex sel_mutex;
    std::string awaiting_transfer_id;
    std::vector<std::string> awaiting_item_ids;
    std::string last_secret_token;

    clipqs::transfer::UiEventCallbacks cbs;
    cbs.on_selection_required = [&](const clipqs::transfer::TransferSnapshot& snap) {
        std::lock_guard<std::mutex> lock(sel_mutex);
        awaiting_transfer_id = snap.transfer_id;
        awaiting_item_ids.clear();
        for (const auto& it : snap.items) {
            awaiting_item_ids.push_back(it.item_id);
        }
    };
    coord.set_callbacks(std::move(cbs));

    clipqs::transport::TlsServerConfig srv_cfg;
    srv_cfg.bind_address = "0.0.0.0";
    srv_cfg.port = tls_port;
    srv_cfg.allow_ephemeral_fallback = true;
    srv_cfg.io_threads = 4;
    srv_cfg.enable_pure_wss_benchmark = enable_bench;

    clipqs::transport::TlsServer tls_server(store, coord, srv_cfg);
    if (!tls_server.start(err)) {
        std::cerr << "TlsServer start error: " << err << "\n";
        return 1;
    }

    const auto lan_ips = clipqs::discovery::preferred_lan_ips(4);
    clipqs::discovery::MdnsAdvertiser mdns;
    clipqs::discovery::MdnsServiceInfo mdns_info;
    mdns_info.server_id = identity.server_id;
    mdns_info.server_name = identity.server_name;
    mdns_info.server_host = identity.server_host;
    mdns_info.cert_sha256_prefix = identity.cert_sha256_hex.substr(0, 16);
    mdns_info.primary_ipv4 = lan_ips.empty() ? std::string("127.0.0.1") : lan_ips.front();
    mdns_info.port = tls_server.bound_port();
    std::string mdns_err;
    mdns.start(mdns_info, mdns_err);

    asio::io_context ctrl_ioc;
    tcp::acceptor ctrl_acceptor(ctrl_ioc, tcp::endpoint(asio::ip::make_address("127.0.0.1"), ctrl_port));

    std::cout << "LAN_HARNESS_READY tls_port=" << tls_server.bound_port()
              << " ctrl_port=" << ctrl_port
              << " primary_ip=" << mdns_info.primary_ipv4 << "\n" << std::flush;

    // Apples-to-apples Raw TCP server (port+1 = 48723 default):
    // - op=1 (upload): streams len bytes of real payload into IncrementalSha256 and returns 64-byte ASCII SHA-256 hex digest.
    // - op=2 (download): streams len bytes of the EXACT seeded PNG payload from tls_server.get_bench_payload().
    // Supports persistent warm TCP connection across multiple frames or fresh cold connection per trial.
    std::atomic<bool> quit{false};
    const std::uint16_t raw_tcp_port = static_cast<std::uint16_t>(ctrl_port + 1);
    std::thread raw_tcp_thread([&quit, raw_tcp_port, &tls_server]() {
        try {
            asio::io_context tcp_ioc;
            tcp::acceptor acc(tcp_ioc, tcp::endpoint(asio::ip::make_address("0.0.0.0"), raw_tcp_port));
            acc.non_blocking(true);
            std::vector<std::uint8_t> recv_buf(131072);
            while (!quit.load()) {
                boost::system::error_code aec;
                tcp::socket s(tcp_ioc);
                acc.accept(s, aec);
                if (aec == asio::error::would_block) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    continue;
                }
                if (aec) break;
                boost::system::error_code opt_ec;
                s.set_option(tcp::no_delay(true), opt_ec);
                std::uint8_t hdr[9] = {};
                boost::system::error_code rec;
                while (!quit.load() && asio::read(s, asio::buffer(hdr, 9), rec) == 9) {
                    std::uint64_t len = 0;
                    std::memcpy(&len, hdr + 1, 8);
                    len = (std::min<std::uint64_t>)(len, 64ULL * 1024ULL * 1024ULL);
                    if (hdr[0] == 1) {
                        clipqs::security::IncrementalSha256 hasher;
                        std::uint64_t rem = len;
                        while (rem > 0) {
                            const std::size_t chunk = static_cast<std::size_t>((std::min<std::uint64_t>)(rem, recv_buf.size()));
                            const std::size_t got = asio::read(s, asio::buffer(recv_buf.data(), chunk), rec);
                            if (got == 0 || rec) break;
                            hasher.update(std::span<const std::uint8_t>(recv_buf.data(), got));
                            rem -= got;
                        }
                        if (rem != 0 || rec) break;
                        const std::string sha_hex = hasher.finish_hex();  // 64 ASCII chars
                        asio::write(s, asio::buffer(sha_hex.data(), sha_hex.size()), rec);
                    } else if (hdr[0] == 2) {
                        auto snap = tls_server.get_bench_payload();
                        if (!snap || len == 0 || len > snap->size()) {
                            break;
                        }
                        std::uint64_t off = 0;
                        while (off < len) {
                            const std::size_t chunk = static_cast<std::size_t>((std::min<std::uint64_t>)(len - off, 131072ULL));
                            asio::write(s, asio::buffer(snap->data() + off, chunk), rec);
                            if (rec) break;
                            off += chunk;
                        }
                    } else {
                        break;
                    }
                    if (rec) break;
                }
            }
        } catch (...) {
        }
    });

    TrialSampler sampler;
    while (!quit.load()) {
        boost::system::error_code a_ec;
        tcp::socket sock(ctrl_ioc);
        ctrl_acceptor.accept(sock, a_ec);
        if (a_ec) {
            break;
        }
        try {
            asio::streambuf sbuf;
            while (!quit.load()) {
                boost::system::error_code r_ec;
                const std::size_t n = asio::read_until(sock, sbuf, '\n', r_ec);
                if (r_ec || n == 0) {
                    break;
                }
                std::istream is(&sbuf);
                std::string line;
                std::getline(is, line);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty()) continue;

                nlohmann::json req = nlohmann::json::parse(line);
                const std::string cmd = req.value("cmd", "");
                nlohmann::json resp = {{"ok", true}};

                if (cmd == "get_qr") {
                    const auto ps = store.begin_pairing(120);
                    last_secret_token = ps.pairing_token;
                    clipqs::protocol::QrPairingPayload qr;
                    qr.v = 1;
                    qr.service = "clipqs";
                    qr.server_id = identity.server_id;
                    qr.server_name = identity.server_name;
                    qr.server_host = identity.server_host;
                    qr.endpoints = clipqs::discovery::preferred_lan_ips(4);
                    qr.port = tls_server.bound_port();
                    qr.cert_sha256 = identity.cert_sha256_hex;
                    qr.spki_sha256 = identity.spki_sha256_base64;
                    qr.pairing_token = ps.pairing_token;
                    qr.expires_at_ms = ps.expires_at_ms;
                    resp["qr"] = clipqs::protocol::make_qr_pairing_json(qr);
                } else if (cmd == "begin_trial_sample") {
                    tls_server.reset_bench_metrics();
                    sampler.begin();
                } else if (cmd == "end_trial_sample") {
                    double cpu_delta = 0.0, peak_rss = 0.0, proc_hwm = 0.0;
                    sampler.end(cpu_delta, peak_rss, proc_hwm);
                    resp["serverCpuDeltaMs"] = cpu_delta;
                    resp["serverTrialPeakRssMb"] = peak_rss;
                    resp["serverProcHwmMb"] = proc_hwm;
                    resp["serverQueueHwmBytes"] = tls_server.max_outbound_ws_queue_bytes();
                } else if (cmd == "get_clipboard") {
                    const auto cap = clip_bridge.capture_current_clipboard();
                    resp["ok"] = cap.ok;
                    resp["errorCode"] = cap.error_code;
                    if (cap.ok) {
                        resp["kind"] = cap.kind == clipqs::protocol::ItemKind::Text ? "text" : "image";
                        resp["mimeType"] = cap.mime_type;
                        resp["sha256"] = cap.sha256_hex;
                        if (cap.kind == clipqs::protocol::ItemKind::Text) {
                            resp["sizeBytes"] = cap.text_utf8.size();
                            resp["textBase64Url"] = clipqs::security::base64url_encode(
                                std::span<const std::uint8_t>(
                                    reinterpret_cast<const std::uint8_t*>(cap.text_utf8.data()),
                                    cap.text_utf8.size()));
                        } else {
                            resp["sizeBytes"] = cap.encoded_bytes.size();
                            resp["width"] = cap.width;
                            resp["height"] = cap.height;
                            if (req.value("includeData", false)) {
                                resp["dataBase64Url"] = clipqs::security::base64url_encode(cap.encoded_bytes);
                            }
                        }
                    }
                } else if (cmd == "set_clipboard_text") {
                    std::vector<std::uint8_t> raw;
                    clipqs::security::base64url_decode(req.value("textBase64Url", ""), raw);
                    const std::string text(reinterpret_cast<const char*>(raw.data()), raw.size());
                    const auto wr = clip_bridge.apply_text(text);
                    resp["ok"] = wr.ok;
                    resp["errorCode"] = wr.error_code;
                } else if (cmd == "set_settings") {
                    auto cfg = store.load_settings();
                    if (req.contains("requireReceiveConfirmation")) {
                        cfg.require_receive_confirmation = req.at("requireReceiveConfirmation").get<bool>();
                    }
                    std::string serr;
                    resp["ok"] = store.save_settings(cfg, serr);
                } else if (cmd == "send_current_clipboard") {
                    const auto snap = coord.start_send_from_windows_clipboard();
                    resp["transferId"] = snap.transfer_id;
                    resp["state"] = clipqs::protocol::transfer_state_to_string(snap.state);
                    resp["ok"] = !snap.transfer_id.empty() && snap.state != clipqs::protocol::TransferState::Failed;
                    resp["errorCode"] = snap.error_code;
                } else if (cmd == "send_text") {
                    std::vector<std::uint8_t> raw;
                    clipqs::security::base64url_decode(req.value("textBase64Url", ""), raw);
                    const std::string text(reinterpret_cast<const char*>(raw.data()), raw.size());
                    const auto wr = clip_bridge.apply_text(text);
                    if (!wr.ok) {
                        resp["ok"] = false;
                        resp["errorCode"] = wr.error_code;
                    } else {
                        const auto snap = coord.start_send_from_windows_clipboard();
                        resp["transferId"] = snap.transfer_id;
                        resp["state"] = clipqs::protocol::transfer_state_to_string(snap.state);
                    }
                } else if (cmd == "send_image") {
                    std::vector<std::uint8_t> img_bytes;
                    clipqs::security::base64url_decode(req.value("dataBase64Url", ""), img_bytes);
                    const std::string mime = req.value("mimeType", "image/png");
                    const auto wr = clip_bridge.apply_encoded_image(img_bytes, mime);
                    if (!wr.ok) {
                        resp["ok"] = false;
                        resp["errorCode"] = wr.error_code;
                    } else {
                        const auto snap = coord.start_send_from_windows_clipboard();
                        resp["transferId"] = snap.transfer_id;
                        resp["state"] = clipqs::protocol::transfer_state_to_string(snap.state);
                    }
                } else if (cmd == "select_last") {
                    std::string tid;
                    {
                        std::lock_guard<std::mutex> lock(sel_mutex);
                        tid = awaiting_transfer_id;
                    }
                    const std::string iid = req.value("itemId", "");
                    resp["ok"] = !tid.empty() && coord.select_and_apply_item(tid, iid);
                } else if (cmd == "status") {
                    const auto peer = coord.active_peer();
                    const auto last = coord.active_or_last_transfer();
                    std::size_t temp_count = 0;
                    const auto tdir = root / "temp_transfers";
                    if (std::filesystem::exists(tdir, ec)) {
                        for (const auto& _ : std::filesystem::recursive_directory_iterator(tdir, ec)) {
                            (void)_;
                            ++temp_count;
                        }
                    }
                    std::size_t leaked = 0;
                    for (const auto& e : coord.recent_audit_logs()) {
                        const std::string s = e.event + " " + e.state + " " + e.error_code;
                        if (!last_secret_token.empty() && s.find(last_secret_token) != std::string::npos) {
                            ++leaked;
                        }
                    }
                    resp["peerConnected"] = peer.has_value();
                    resp["tempLeftoverCount"] = temp_count;
                    resp["auditLeakCount"] = leaked;
                    resp["serverCpuMs"] = process_cpu_ms();
                    resp["serverRssMb"] = current_rss_mb();
                    resp["serverProcHwmMb"] = proc_hwm_rss_mb();
                    resp["serverQueueHwmBytes"] = tls_server.max_outbound_ws_queue_bytes();
                    if (last.has_value()) {
                        resp["lastTransferId"] = last->transfer_id;
                        resp["lastState"] = clipqs::protocol::transfer_state_to_string(last->state);
                        resp["lastErrorCode"] = last->error_code;
                    }
                    std::lock_guard<std::mutex> lock(sel_mutex);
                    resp["awaitingTransferId"] = awaiting_transfer_id;
                    resp["awaitingItemIds"] = awaiting_item_ids;
                } else if (cmd == "revoke_all") {
                    for (const auto& d : store.list_devices()) {
                        std::string r_err;
                        coord.revoke_device_and_disconnect(d.device_id, r_err);
                    }
                } else if (cmd == "quit") {
                    quit.store(true);
                }

                const std::string out = resp.dump() + "\n";
                asio::write(sock, asio::buffer(out));
            }
        } catch (...) {
        }
    }

    if (raw_tcp_thread.joinable()) {
        raw_tcp_thread.join();
    }
    mdns.stop();
    tls_server.stop();
    std::filesystem::remove_all(root, ec);
    return 0;
}
