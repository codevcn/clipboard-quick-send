#pragma once

#include "protocol/protocol_types.hpp"
#include "security/trust_store.hpp"
#include "transfer/transfer_coordinator.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace clipqs::transport {

struct TlsServerConfig {
    std::string bind_address = "0.0.0.0";
    std::uint16_t port = clipqs::protocol::kDefaultPort;
    bool allow_ephemeral_fallback = true;
    int io_threads = 3;
    clipqs::protocol::ProtocolLimits limits;
    // Production stays false! Enabled solely by the Phase 5 benchmark harness for C36 comparison.
    bool enable_pure_wss_benchmark = false;
};

class TlsServer {
public:
    TlsServer(
        clipqs::security::TrustStore& trust_store,
        clipqs::transfer::TransferCoordinator& coordinator,
        const TlsServerConfig& config = {});
    ~TlsServer();

    TlsServer(const TlsServer&) = delete;
    TlsServer& operator=(const TlsServer&) = delete;

    void set_pairing_approval_callback(clipqs::security::PairingApprovalCallback cb);
    void set_pairing_completed_callback(std::function<void(bool accepted, std::string_view device_name)> cb);

    bool start(std::string& out_error);
    void stop();

    bool is_running() const;
    std::uint16_t bound_port() const;

    // Benchmark introspection helpers (used only by test/benchmark harnesses).
    std::shared_ptr<const std::vector<std::uint8_t>> get_bench_payload() const;
    std::size_t max_outbound_ws_queue_bytes() const;
    void reset_bench_metrics();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace clipqs::transport
