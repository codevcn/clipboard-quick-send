#include "transport/tls_server.hpp"

#include "discovery/network_utils.hpp"
#include "protocol/protocol_codec.hpp"
#include "security/crypto_win.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/bind_executor.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/http/buffer_body.hpp>
#include <boost/beast/http/empty_body.hpp>
#include <boost/beast/http/parser.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/serializer.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/write.hpp>
#include <boost/beast/ssl/ssl_stream.hpp>
#include <boost/beast/websocket/rfc6455.hpp>
#include <boost/beast/websocket/stream.hpp>

#include <nlohmann/json.hpp>
#include <openssl/ssl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

namespace clipqs::transport {
namespace asio = boost::asio;
namespace ssl = asio::ssl;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
using tcp = asio::ip::tcp;

namespace {

constexpr std::size_t kMaxHttpHeaderBytes = 16384;
constexpr std::size_t kMaxPairingBodyBytes = 16384;
constexpr std::size_t kMaxConcurrentConnections = 16;
constexpr std::size_t kMaxPairWorkers = 2;
constexpr std::size_t kMaxOutboundQueueFrames = 64;
constexpr std::size_t kMaxOutboundQueueBytes = 4ULL * 1024ULL * 1024ULL;
constexpr int kUnauthWssTimeoutSeconds = 10;
constexpr std::size_t kMaxPreAuthWssFrames = 8;
constexpr std::size_t kMaxWssFramesPerSec = 2000;

bool is_lan_peer_address(const asio::ip::address& addr) {
    if (addr.is_v6()) {
        const auto v6 = addr.to_v6();
        if (v6.is_v4_mapped()) {
            return is_lan_peer_address(asio::ip::make_address_v4(asio::ip::v4_mapped, v6));
        }
        // Only host loopback (::1) or directly connected L2 link-local (fe80::/10); reject routed fc00::/7 or global.
        return v6.is_loopback() || v6.is_link_local();
    }
    if (!addr.is_v4()) {
        return false;
    }
    const std::uint32_t peer_host_order = addr.to_v4().to_uint();
    if (((peer_host_order >> 24) & 0xFFU) == 127U) {
        return true;
    }

    static std::mutex cache_mu;
    static std::chrono::steady_clock::time_point last_refresh{};
    static std::vector<clipqs::discovery::LocalIpv4Subnet> cached_subnets;
    std::vector<clipqs::discovery::LocalIpv4Subnet> subnets_copy;
    {
        std::lock_guard<std::mutex> lock(cache_mu);
        const auto now = std::chrono::steady_clock::now();
        if (last_refresh.time_since_epoch().count() == 0 ||
            now - last_refresh >= std::chrono::seconds(1)) {
            cached_subnets = clipqs::discovery::enumerate_local_ipv4_subnets();
            last_refresh = now;
        }
        subnets_copy = cached_subnets;
    }
    return clipqs::discovery::is_ipv4_on_direct_local_subnet(peer_host_order, subnets_copy);
}

std::uint64_t parse_query_uint64(std::string_view target, std::string_view key, std::uint64_t fallback) {
    const auto q = target.find('?');
    if (q == std::string_view::npos) return fallback;
    std::string_view qs = target.substr(q + 1);
    while (!qs.empty()) {
        const auto amp = qs.find('&');
        const auto pair = amp == std::string_view::npos ? qs : qs.substr(0, amp);
        const auto eq = pair.find('=');
        if (eq != std::string_view::npos && pair.substr(0, eq) == key) {
            try {
                const std::string val(pair.substr(eq + 1));
                std::size_t idx = 0;
                const std::uint64_t n = std::stoull(val, &idx);
                if (idx == val.size()) return n;
            } catch (...) {
            }
        }
        if (amp == std::string_view::npos) break;
        qs = qs.substr(amp + 1);
    }
    return fallback;
}

std::string strip_query(std::string_view target) {
    const auto q = target.find('?');
    return std::string(q == std::string_view::npos ? target : target.substr(0, q));
}

bool split_path_segments(std::string_view path, std::vector<std::string>& out) {
    out.clear();
    std::size_t i = 0;
    while (i < path.size()) {
        while (i < path.size() && path[i] == '/') {
            ++i;
        }
        if (i >= path.size()) {
            break;
        }
        const std::size_t next = path.find('/', i);
        const auto seg = next == std::string_view::npos ? path.substr(i) : path.substr(i, next - i);
        if (seg == ".." || seg.find('\\') != std::string_view::npos) {
            return false;
        }
        out.emplace_back(seg);
        if (next == std::string_view::npos) {
            break;
        }
        i = next + 1;
    }
    return true;
}

std::string extract_bearer_token(std::string_view auth_header) {
    constexpr std::string_view prefix = "Bearer ";
    if (auth_header.size() <= prefix.size()) {
        return {};
    }
    if (auth_header.substr(0, prefix.size()) != prefix) {
        return {};
    }
    return std::string(auth_header.substr(prefix.size()));
}

http::response<http::string_body> make_json_response(
    http::status status,
    unsigned version,
    bool keep_alive,
    const nlohmann::json& body) {
    http::response<http::string_body> res{status, version};
    res.set(http::field::server, "ClipboardQuickSend/1.0");
    res.set(http::field::content_type, "application/json; charset=utf-8");
    res.set(http::field::cache_control, "no-store");
    res.keep_alive(keep_alive);
    res.body() = body.dump();
    res.prepare_payload();
    return res;
}

http::response<http::string_body> make_error_response(
    http::status status,
    unsigned version,
    bool keep_alive,
    std::string_view code,
    std::string_view message) {
    return make_json_response(
        status,
        version,
        keep_alive,
        {
            {"errorCode", code},
            {"errorMessage", message},
        });
}

http::status map_http_status(int code) {
    switch (code) {
        case 200: return http::status::ok;
        case 400: return http::status::bad_request;
        case 401: return http::status::unauthorized;
        case 403: return http::status::forbidden;
        case 404: return http::status::not_found;
        case 409: return http::status::conflict;
        case 411: return http::status::length_required;
        case 413: return http::status::payload_too_large;
        case 422: return http::status::unprocessable_entity;
        case 503: return http::status::service_unavailable;
        default: return http::status::internal_server_error;
    }
}

}  // namespace

class HttpSession;

struct ServerSharedContext {
    struct PairWorkerEntry {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };

    struct ActiveHttpStream {
        std::uint64_t id = 0;
        std::string transfer_id;
        std::string device_id;
        asio::any_io_executor exec;
        std::weak_ptr<HttpSession> session;
    };

    clipqs::security::TrustStore& trust_store;
    clipqs::transfer::TransferCoordinator& coordinator;
    TlsServerConfig config;
    std::mutex cb_mutex;
    clipqs::security::PairingApprovalCallback pairing_approval_cb;
    std::function<void(bool, std::string_view)> pairing_completed_cb;
    std::atomic<std::size_t> active_connections{0};
    std::mutex pair_workers_mutex;
    std::vector<PairWorkerEntry> pair_workers;

    std::mutex streams_mutex;
    std::uint64_t next_stream_id = 1;
    std::vector<ActiveHttpStream> active_streams;

    // Optional C36 apples-to-apples benchmark payload storage (enabled only when config.enable_pure_wss_benchmark).
    std::mutex bench_mutex;
    std::shared_ptr<const std::vector<std::uint8_t>> bench_payload;
    std::string bench_payload_sha256;
    std::atomic<std::size_t> bench_ws_queue_hwm{0};

    void record_ws_queue_bytes(std::size_t val) {
        std::size_t cur = bench_ws_queue_hwm.load(std::memory_order_relaxed);
        while (val > cur && !bench_ws_queue_hwm.compare_exchange_weak(cur, val, std::memory_order_relaxed)) {}
    }

    ServerSharedContext(
        clipqs::security::TrustStore& ts,
        clipqs::transfer::TransferCoordinator& coord,
        TlsServerConfig cfg)
        : trust_store(ts), coordinator(coord), config(std::move(cfg)) {}

    std::uint64_t register_http_stream(
        std::string transfer_id,
        std::string device_id,
        asio::any_io_executor exec,
        std::weak_ptr<HttpSession> session) {
        std::lock_guard<std::mutex> lock(streams_mutex);
        const std::uint64_t id = next_stream_id++;
        active_streams.push_back(ActiveHttpStream{
            id, std::move(transfer_id), std::move(device_id), std::move(exec), std::move(session)});
        return id;
    }

    void unregister_http_stream(std::uint64_t id) {
        if (id == 0) return;
        std::lock_guard<std::mutex> lock(streams_mutex);
        for (auto it = active_streams.begin(); it != active_streams.end();) {
            if (it->id == id || it->session.expired()) {
                it = active_streams.erase(it);
            } else {
                ++it;
            }
        }
    }

    void abort_streams_for_transfer(std::string_view transfer_id);
    void abort_streams_for_device(std::string_view device_id);
    void abort_all_streams();

    void reap_finished_pair_workers_locked() {
        for (auto it = pair_workers.begin(); it != pair_workers.end();) {
            if (it->done && it->done->load(std::memory_order_acquire)) {
                if (it->thread.joinable()) {
                    it->thread.join();
                }
                it = pair_workers.erase(it);
            } else {
                ++it;
            }
        }
    }

    void join_all_pair_workers() {
        std::vector<PairWorkerEntry> workers;
        {
            std::lock_guard<std::mutex> lock(pair_workers_mutex);
            workers = std::move(pair_workers);
        }
        for (auto& w : workers) {
            if (w.thread.joinable()) {
                w.thread.join();
            }
        }
    }
};

struct ConnectionSlot {
    std::shared_ptr<ServerSharedContext> ctx;
    explicit ConnectionSlot(std::shared_ptr<ServerSharedContext> c) : ctx(std::move(c)) {
        if (ctx) {
            ctx->active_connections.fetch_add(1, std::memory_order_relaxed);
        }
    }
    ~ConnectionSlot() {
        if (ctx) {
            ctx->active_connections.fetch_sub(1, std::memory_order_relaxed);
        }
    }
    ConnectionSlot(const ConnectionSlot&) = delete;
    ConnectionSlot& operator=(const ConnectionSlot&) = delete;
};

class WebSocketSession : public std::enable_shared_from_this<WebSocketSession> {
public:
    WebSocketSession(
        beast::ssl_stream<beast::tcp_stream>&& stream,
        std::shared_ptr<ServerSharedContext> ctx,
        std::shared_ptr<ConnectionSlot> slot)
        : ws_(std::move(stream)),
          ctx_(std::move(ctx)),
          slot_(std::move(slot)),
          auth_timer_(ws_.get_executor()) {}

    ~WebSocketSession() {
        auth_timer_.cancel();
        notify_disconnected();
    }

    template <class Body, class Allocator>
    void run(http::request<Body, http::basic_fields<Allocator>> req) {
        beast::get_lowest_layer(ws_).expires_never();
        ws_.set_option(websocket::stream_base::timeout::suggested(beast::role_type::server));
        if (ctx_->config.enable_pure_wss_benchmark) {
            ws_.read_message_max(1024ULL * 1024ULL);  // 1 MiB binary chunk for C36 benchmark mode
        } else {
            ws_.read_message_max(ctx_->config.limits.max_control_message_bytes);
        }

        ws_.set_option(websocket::stream_base::decorator([](websocket::response_type& res) {
            res.set(http::field::server, "ClipboardQuickSend/1.0");
        }));

        auto self = shared_from_this();
        ws_.async_accept(req, [self](beast::error_code ec) {
            if (ec) {
                return;
            }
            self->on_accepted();
        });
    }

private:
    void on_accepted() {
        clipqs::transfer::SessionOutboundSink sink;
        auto weak_self = weak_from_this();
        auto exec = ws_.get_executor();

        sink.send_text = [weak_self, exec](std::string_view text) {
            auto msg = std::make_shared<std::string>(text);
            asio::post(exec, [weak_self, msg]() {
                if (auto s = weak_self.lock()) {
                    s->enqueue_outbound(std::move(*msg), false);
                }
            });
        };
        sink.close_socket = [weak_self, exec](std::string_view) {
            asio::post(exec, [weak_self]() {
                if (auto s = weak_self.lock()) {
                    s->initiate_close();
                }
            });
        };

        session_id_ = ctx_->coordinator.on_wss_connected(std::move(sink));
        registered_ = true;
        rate_window_start_ = std::chrono::steady_clock::now();

        auth_timer_.expires_after(std::chrono::seconds(kUnauthWssTimeoutSeconds));
        auth_timer_.async_wait([weak_self](beast::error_code ec) {
            if (ec) {
                return;
            }
            if (auto s = weak_self.lock()) {
                if (!s->closing_ && !s->ctx_->coordinator.is_session_authenticated(s->session_id_)) {
                    s->initiate_close();
                }
            }
        });
        do_read();
    }

    void notify_disconnected() {
        if (registered_ && !disconnected_notified_.exchange(true)) {
            ctx_->coordinator.on_wss_disconnected(session_id_);
        }
    }

    void enqueue_outbound(std::string payload, bool binary) {
        if (closing_) {
            return;
        }
        const std::size_t incoming_sz = payload.size();
        if (outbound_queue_.size() >= kMaxOutboundQueueFrames ||
            outbound_queued_bytes_ + incoming_sz > kMaxOutboundQueueBytes) {
            initiate_close();
            return;
        }
        outbound_queued_bytes_ += incoming_sz;
        ctx_->record_ws_queue_bytes(outbound_queued_bytes_);
        outbound_queue_.push_back(OutboundFrame{std::move(payload), binary});
        if (!writing_) {
            do_write();
        }
    }

    void do_write() {
        if (outbound_queue_.empty()) {
            if (bench_dl_remaining_ > 0 && ctx_->config.enable_pure_wss_benchmark && !closing_) {
                pump_next_bench_dl_chunk();
                if (outbound_queue_.empty()) {
                    writing_ = false;
                    return;
                }
            } else {
                writing_ = false;
                return;
            }
        }
        writing_ = true;
        ws_.binary(outbound_queue_.front().binary);
        ws_.text(!outbound_queue_.front().binary);
        auto self = shared_from_this();
        ws_.async_write(
            asio::buffer(outbound_queue_.front().data),
            [self](beast::error_code ec, std::size_t) {
                const std::size_t popped_sz = self->outbound_queue_.front().data.size();
                self->outbound_queue_.pop_front();
                self->outbound_queued_bytes_ =
                    self->outbound_queued_bytes_ >= popped_sz
                        ? (self->outbound_queued_bytes_ - popped_sz)
                        : 0;
                if (ec) {
                    self->closing_ = true;
                    self->writing_ = false;
                    self->auth_timer_.cancel();
                    self->notify_disconnected();
                    return;
                }
                self->do_write();
            });
    }

    void do_read() {
        in_buffer_.consume(in_buffer_.size());
        auto self = shared_from_this();
        ws_.async_read(in_buffer_, [self](beast::error_code ec, std::size_t) {
            if (ec) {
                self->closing_ = true;
                self->auth_timer_.cancel();
                self->notify_disconnected();
                return;
            }
            const bool authed = self->ctx_->coordinator.is_session_authenticated(self->session_id_);
            if (!authed) {
                if (++self->pre_auth_frames_ > kMaxPreAuthWssFrames) {
                    self->initiate_close();
                    return;
                }
            } else {
                self->auth_timer_.cancel();
            }
            if (!self->ctx_->config.enable_pure_wss_benchmark) {
                const auto now = std::chrono::steady_clock::now();
                if (now - self->rate_window_start_ >= std::chrono::seconds(1)) {
                    self->rate_window_start_ = now;
                    self->frames_in_window_ = 0;
                }
                if (++self->frames_in_window_ > kMaxWssFramesPerSec) {
                    self->initiate_close();
                    return;
                }
            }
            if (self->ws_.got_binary()) {
                if (!self->ctx_->config.enable_pure_wss_benchmark || !authed) {
                    self->initiate_close();
                    return;
                }
                self->handle_benchmark_binary_frame();
            } else {
                const std::string msg = beast::buffers_to_string(self->in_buffer_.data());
                self->ctx_->coordinator.on_wss_message(self->session_id_, msg);
            }
            if (!self->closing_) {
                self->do_read();
            }
        });
    }

    // Handles optional C36 Pure-WSS binary chunk benchmark frames (never active in production).
    void handle_benchmark_binary_frame() {
        const auto raw = beast::buffers_to_string(in_buffer_.data());
        if (raw.size() < 8 || std::memcmp(raw.data(), "CQWB", 4) != 0) {
            return;
        }
        const std::uint8_t flag = static_cast<std::uint8_t>(raw[4]);
        const auto chunk = std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(raw.data() + 8),
            raw.size() - 8);
        if (flag == 0) {
            if (!bench_hasher_) {
                bench_hasher_ = std::make_unique<clipqs::security::IncrementalSha256>();
                bench_bytes_ = 0;
            }
            bench_hasher_->update(chunk);
            bench_bytes_ += chunk.size();
        } else if (flag == 1) {
            if (!bench_hasher_) {
                bench_hasher_ = std::make_unique<clipqs::security::IncrementalSha256>();
                bench_bytes_ = 0;
            }
            bench_hasher_->update(chunk);
            bench_bytes_ += chunk.size();
            const std::string digest = bench_hasher_->finish_hex();
            const std::uint64_t total_bytes = bench_bytes_;
            bench_hasher_.reset();
            bench_bytes_ = 0;
            nlohmann::json ack = {
                {"type", "bench.ack"},
                {"bytes", total_bytes},
                {"sha256", digest},
            };
            enqueue_outbound(ack.dump(), false);
        } else if (flag == 2 && raw.size() >= 16) {
            std::uint64_t total_req = 0;
            std::memcpy(&total_req, raw.data() + 8, sizeof(total_req));
            total_req = std::min<std::uint64_t>(total_req, ctx_->config.limits.max_image_encoded_bytes);
            std::shared_ptr<const std::vector<std::uint8_t>> snap;
            {
                std::lock_guard<std::mutex> lock(ctx_->bench_mutex);
                snap = ctx_->bench_payload;
            }
            if (!snap || total_req == 0 || total_req > snap->size()) {
                nlohmann::json err_ack = {
                    {"type", "bench.ack"},
                    {"bytes", 0},
                    {"error", "ERR_BENCH_UNSEEDED"},
                };
                enqueue_outbound(err_ack.dump(), false);
                return;
            }
            bench_dl_snapshot_ = std::move(snap);
            bench_dl_offset_ = 0;
            bench_dl_remaining_ = total_req;
            bench_dl_total_ = total_req;
            bench_dl_hasher_ = std::make_unique<clipqs::security::IncrementalSha256>();
            pump_next_bench_dl_chunk();
        }
    }

    void pump_next_bench_dl_chunk() {
        const std::size_t chunk_sz = ctx_->config.limits.streaming_chunk_bytes;
        if (bench_dl_remaining_ > 0 && bench_dl_hasher_ && bench_dl_snapshot_) {
            const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(bench_dl_remaining_, chunk_sz));
            const std::uint8_t* ptr = bench_dl_snapshot_->data() + bench_dl_offset_;
            bench_dl_hasher_->update(std::span<const std::uint8_t>(ptr, n));
            std::string frame(8 + n, '\0');
            std::memcpy(frame.data(), "CQWB", 4);
            frame[4] = (bench_dl_remaining_ == n) ? 1 : 0;
            std::memcpy(frame.data() + 8, ptr, n);
            bench_dl_offset_ += n;
            bench_dl_remaining_ -= n;
            enqueue_outbound(std::move(frame), true);
            if (bench_dl_remaining_ == 0) {
                nlohmann::json ack = {
                    {"type", "bench.ack"},
                    {"bytes", bench_dl_total_},
                    {"sha256", bench_dl_hasher_->finish_hex()},
                };
                bench_dl_hasher_.reset();
                bench_dl_snapshot_.reset();
                enqueue_outbound(ack.dump(), false);
            }
        }
    }

    void initiate_close() {
        if (closing_) {
            return;
        }
        closing_ = true;
        auth_timer_.cancel();
        notify_disconnected();
        auto self = shared_from_this();
        ws_.async_close(websocket::close_code::normal, [self](beast::error_code) {});
    }

    struct OutboundFrame {
        std::string data;
        bool binary = false;
    };

    websocket::stream<beast::ssl_stream<beast::tcp_stream>> ws_;
    std::shared_ptr<ServerSharedContext> ctx_;
    std::shared_ptr<ConnectionSlot> slot_;
    asio::steady_timer auth_timer_;
    beast::flat_buffer in_buffer_;
    std::deque<OutboundFrame> outbound_queue_;
    std::size_t outbound_queued_bytes_ = 0;
    std::size_t pre_auth_frames_ = 0;
    std::chrono::steady_clock::time_point rate_window_start_{};
    std::size_t frames_in_window_ = 0;
    bool writing_ = false;
    bool closing_ = false;
    bool registered_ = false;
    std::atomic<bool> disconnected_notified_{false};
    std::string session_id_;
    std::unique_ptr<clipqs::security::IncrementalSha256> bench_hasher_;
    std::uint64_t bench_bytes_ = 0;
    std::unique_ptr<clipqs::security::IncrementalSha256> bench_dl_hasher_;
    std::shared_ptr<const std::vector<std::uint8_t>> bench_dl_snapshot_;
    std::size_t bench_dl_offset_ = 0;
    std::uint64_t bench_dl_remaining_ = 0;
    std::uint64_t bench_dl_total_ = 0;
};

class HttpSession : public std::enable_shared_from_this<HttpSession> {
public:
    HttpSession(
        tcp::socket&& socket,
        ssl::context& ssl_ctx,
        std::shared_ptr<ServerSharedContext> ctx,
        std::shared_ptr<ConnectionSlot> slot)
        : stream_(std::move(socket), ssl_ctx),
          ctx_(std::move(ctx)),
          slot_(std::move(slot)) {}

    void run() {
        auto self = shared_from_this();
        asio::dispatch(stream_.get_executor(), [self]() {
            beast::get_lowest_layer(self->stream_).expires_after(std::chrono::seconds(10));
            self->stream_.async_handshake(ssl::stream_base::server, [self](beast::error_code ec) {
                if (ec) {
                    return;  // Rejects plaintext HTTP/WS immediately at TLS layer.
                }
                self->read_next_header();
            });
        });
    }

    void force_abort_io() {
        if (aborted_.exchange(true, std::memory_order_acq_rel)) {
            return;
        }
        beast::get_lowest_layer(stream_).cancel();
        beast::get_lowest_layer(stream_).close();
    }

private:
    void read_next_header() {
        header_parser_ = std::make_unique<http::request_parser<http::empty_body>>();
        header_parser_->header_limit(static_cast<std::uint32_t>(kMaxHttpHeaderBytes));
        header_parser_->body_limit(ctx_->config.limits.max_image_encoded_bytes);

        beast::get_lowest_layer(stream_).expires_after(std::chrono::seconds(15));
        auto self = shared_from_this();
        http::async_read_header(stream_, buffer_, *header_parser_, [self](beast::error_code ec, std::size_t) {
            if (ec) {
                if (ec != http::error::end_of_stream) {
                    self->do_eof();
                }
                return;
            }
            self->route_after_headers();
        });
    }

    void route_after_headers() {
        auto& req_hdr = header_parser_->get();
        const std::string path = strip_query(std::string_view(req_hdr.target().data(), req_hdr.target().size()));
        const unsigned ver = req_hdr.version();
        const bool keep_alive = req_hdr.keep_alive();

        // 1. WebSocket Upgrade: GET /v1/ws
        if (websocket::is_upgrade(req_hdr)) {
            if (path != "/v1/ws") {
                send_string_response(make_error_response(
                    http::status::not_found, ver, false, "ERR_MALFORMED_MESSAGE", "Invalid WebSocket path"));
                return;
            }
            auto ws_req = header_parser_->release();
            header_parser_.reset();
            auto ws = std::make_shared<WebSocketSession>(std::move(stream_), ctx_, std::move(slot_));
            ws->run(std::move(ws_req));
            return;
        }

        std::vector<std::string> segs;
        if (!split_path_segments(path, segs)) {
            send_string_response(make_error_response(
                http::status::bad_request, ver, false, "ERR_MALFORMED_MESSAGE", "Malformed path"));
            return;
        }

        // Optional C36 benchmark-only transport routes (disabled in production).
        if (ctx_->config.enable_pure_wss_benchmark) {
            if (req_hdr.method() == http::verb::post && path == "/v1/bench/seed") {
                handle_bench_seed_headers();
                return;
            }
            if (req_hdr.method() == http::verb::put && path == "/v1/bench/upload") {
                handle_bench_streaming_put();
                return;
            }
            if (req_hdr.method() == http::verb::get && path == "/v1/bench/download") {
                const std::string target_copy(req_hdr.target().data(), req_hdr.target().size());
                drain_empty_or_small_body([self = shared_from_this(), target_copy](http::request<http::string_body> full_req) {
                    self->handle_bench_streaming_get(target_copy, full_req);
                });
                return;
            }
        }

        // 2. PUT /v1/transfers/{transferId}/items/{itemId} — 128 KiB streaming binary upload
        if (req_hdr.method() == http::verb::put &&
            segs.size() == 5 && segs[0] == "v1" && segs[1] == "transfers" && segs[3] == "items") {
            handle_streaming_put(segs[2], segs[4]);
            return;
        }

        // 3. Routes with small / empty request body
        if (req_hdr.method() == http::verb::post && path == "/v1/pair/complete") {
            read_small_body_and_dispatch([self = shared_from_this()](http::request<http::string_body> full_req) {
                self->handle_pair_complete(std::move(full_req));
            });
            return;
        }

        if (req_hdr.method() == http::verb::get && path == "/v1/health") {
            drain_empty_or_small_body([self = shared_from_this()](http::request<http::string_body> full_req) {
                self->handle_health(std::move(full_req));
            });
            return;
        }

        if (req_hdr.method() == http::verb::get &&
            segs.size() == 5 && segs[0] == "v1" && segs[1] == "transfers" && segs[3] == "items") {
            const std::string tid = segs[2];
            const std::string iid = segs[4];
            drain_empty_or_small_body([self = shared_from_this(), tid, iid](http::request<http::string_body> full_req) {
                self->handle_streaming_get(tid, iid, full_req);
            });
            return;
        }

        if (req_hdr.method() == http::verb::delete_ &&
            segs.size() == 3 && segs[0] == "v1" && segs[1] == "transfers") {
            const std::string tid = segs[2];
            drain_empty_or_small_body([self = shared_from_this(), tid](http::request<http::string_body> full_req) {
                self->handle_delete_transfer(tid, full_req);
            });
            return;
        }

        send_string_response(make_error_response(
            http::status::not_found, ver, keep_alive, "ERR_MALFORMED_MESSAGE", "Route not found"));
    }

    template <typename Fn>
    void drain_empty_or_small_body(Fn&& on_done) {
        read_small_body_and_dispatch(std::forward<Fn>(on_done), 1024);
    }

    template <typename Fn>
    void read_small_body_and_dispatch(Fn&& on_done, std::uint64_t limit = kMaxPairingBodyBytes) {
        auto parser = std::make_shared<http::request_parser<http::string_body>>(std::move(*header_parser_));
        header_parser_.reset();
        parser->body_limit(limit);
        const unsigned ver = parser->get().version();
        const bool ka = parser->get().keep_alive();

        beast::get_lowest_layer(stream_).expires_after(std::chrono::seconds(10));
        auto self = shared_from_this();
        http::async_read(
            stream_,
            buffer_,
            *parser,
            [self, parser, ver, ka, cb = std::forward<Fn>(on_done)](beast::error_code ec, std::size_t) mutable {
                if (ec) {
                    if (ec == http::error::body_limit) {
                        self->send_string_response(make_error_response(
                            http::status::payload_too_large, ver, false,
                            "ERR_PAYLOAD_TOO_LARGE", "Request body exceeded route limit"));
                    }
                    return;
                }
                cb(parser->release());
            });
    }

    void handle_health(http::request<http::string_body> req) {
        const auto id_opt = ctx_->trust_store.get_identity();
        if (!id_opt.has_value()) {
            send_string_response(make_error_response(
                http::status::internal_server_error, req.version(), req.keep_alive(),
                "ERR_INTERNAL", "Server identity missing"));
            return;
        }
        send_string_response(make_json_response(
            http::status::ok,
            req.version(),
            req.keep_alive(),
            {
                {"protocolVersion", clipqs::protocol::kProtocolVersion},
                {"serverId", id_opt->server_id},
                {"serverName", id_opt->server_name},
                {"serverHost", id_opt->server_host},
            }));
    }

    void handle_pair_complete(http::request<http::string_body> req) {
        const unsigned ver = req.version();
        const bool ka = req.keep_alive();

        nlohmann::json j;
        std::string json_err;
        if (!clipqs::protocol::parse_strict_json_object(req.body(), j, json_err)) {
            send_string_response(make_error_response(
                http::status::bad_request, ver, ka, "ERR_MALFORMED_MESSAGE", json_err));
            return;
        }
        if (!j.is_object() ||
            !j.contains("protocolVersion") || !j["protocolVersion"].is_number_integer() ||
            !j.contains("pairingToken") || !j["pairingToken"].is_string() ||
            !j.contains("clientDeviceId") || !j["clientDeviceId"].is_string() ||
            !j.contains("clientName") || !j["clientName"].is_string()) {
            send_string_response(make_error_response(
                http::status::bad_request, ver, ka, "ERR_MALFORMED_MESSAGE", "Invalid pairing fields"));
            return;
        }

        clipqs::security::PairingCompleteRequest preq;
        if (!clipqs::protocol::try_extract_int32(j["protocolVersion"], preq.protocol_version)) {
            send_string_response(make_error_response(
                http::status::bad_request, ver, ka, "ERR_MALFORMED_MESSAGE", "protocolVersion integer overflow"));
            return;
        }
        preq.pairing_token = j["pairingToken"].get<std::string>();
        preq.client_device_id = j["clientDeviceId"].get<std::string>();
        preq.client_name = j["clientName"].get<std::string>();

        clipqs::security::PairingApprovalCallback approval_cb;
        std::function<void(bool, std::string_view)> completed_cb;
        {
            std::lock_guard<std::mutex> lock(ctx_->cb_mutex);
            approval_cb = ctx_->pairing_approval_cb;
            completed_cb = ctx_->pairing_completed_cb;
        }

        // Run potentially interactive UI approval on bounded tracked worker threads joined on stop().
        auto self = shared_from_this();
        auto exec = stream_.get_executor();
        auto done = std::make_shared<std::atomic<bool>>(false);
        std::lock_guard<std::mutex> wlock(ctx_->pair_workers_mutex);
        ctx_->reap_finished_pair_workers_locked();
        if (ctx_->pair_workers.size() >= kMaxPairWorkers) {
            send_string_response(make_error_response(
                http::status::service_unavailable, ver, ka,
                "ERR_CONCURRENT_TRANSFER", "Another pairing approval is already active"));
            return;
        }
        ctx_->pair_workers.push_back(ServerSharedContext::PairWorkerEntry{
            std::thread([self, exec, ver, ka, preq = std::move(preq), approval_cb, completed_cb, done]() mutable {
                const auto presp = self->ctx_->trust_store.complete_pairing(preq, approval_cb);
                if (completed_cb) {
                    completed_cb(presp.ok, preq.client_name);
                }
                done->store(true, std::memory_order_release);
                asio::post(exec, [self, ver, ka, presp]() {
                    if (!presp.ok) {
                        self->send_string_response(make_error_response(
                            map_http_status(presp.http_status),
                            ver,
                            ka,
                            presp.error_code,
                            presp.error_message));
                        return;
                    }
                    self->send_string_response(make_json_response(
                        http::status::ok,
                        ver,
                        ka,
                        {
                            {"protocolVersion", clipqs::protocol::kProtocolVersion},
                            {"serverId", presp.server_id},
                            {"serverName", presp.server_name},
                            {"serverHost", presp.server_host},
                            {"deviceSecret", presp.device_secret_base64url},
                        }));
                });
            }),
            done});
    }

    void handle_streaming_put(const std::string& transfer_id, const std::string& item_id) {
        const auto& req_hdr = header_parser_->get();
        const unsigned ver = req_hdr.version();
        const bool ka = req_hdr.keep_alive();

        const auto dev_it = req_hdr.find("X-ClipQS-Device-Id");
        const auto auth_it = req_hdr.find(http::field::authorization);
        const auto cl_it = req_hdr.find(http::field::content_length);

        const std::string device_id = dev_it != req_hdr.end()
                                          ? std::string(dev_it->value().data(), dev_it->value().size())
                                          : "";
        const std::string bearer = auth_it != req_hdr.end()
                                       ? extract_bearer_token(std::string_view(
                                             auth_it->value().data(), auth_it->value().size()))
                                       : "";

        if (cl_it == req_hdr.end()) {
            send_string_response(make_error_response(
                http::status::length_required, ver, false,
                "ERR_SIZE_MISMATCH", "Missing Content-Length header"));
            return;
        }

        std::uint64_t content_length = 0;
        try {
            const std::string cl_str(cl_it->value().data(), cl_it->value().size());
            std::size_t idx = 0;
            content_length = std::stoull(cl_str, &idx);
            if (idx != cl_str.size()) {
                throw std::runtime_error("trailing");
            }
        } catch (...) {
            send_string_response(make_error_response(
                http::status::bad_request, ver, false,
                "ERR_SIZE_MISMATCH", "Invalid Content-Length header"));
            return;
        }

        if (content_length > ctx_->config.limits.max_image_encoded_bytes) {
            send_string_response(make_error_response(
                http::status::payload_too_large, ver, false,
                "ERR_PAYLOAD_TOO_LARGE", "Payload exceeds max limit"));
            return;
        }

        auto upload = std::make_shared<clipqs::transfer::HttpsUploadHandle>(
            ctx_->coordinator.begin_https_upload(
                transfer_id, item_id, device_id, bearer, content_length));
        if (!upload->ok) {
            send_string_response(make_error_response(
                map_http_status(upload->http_status), ver, false,
                upload->error_code, upload->error_message));
            return;
        }

        auto put_parser = std::make_shared<http::request_parser<http::buffer_body>>(
            std::move(*header_parser_));
        header_parser_.reset();
        put_parser->body_limit(content_length);

        const std::size_t chunk_cap = ctx_->config.limits.streaming_chunk_bytes;
        auto chunk_buf = std::make_shared<std::vector<std::uint8_t>>(chunk_cap);
        const std::uint64_t sid = ctx_->register_http_stream(
            transfer_id, device_id, stream_.get_executor(), weak_from_this());
        auto stream_guard = std::shared_ptr<void>(nullptr, [ctx = ctx_, sid](void*) {
            if (ctx) ctx->unregister_http_stream(sid);
        });

        read_put_chunk(put_parser, upload, chunk_buf, std::move(stream_guard), ver, ka);
    }

    void read_put_chunk(
        std::shared_ptr<http::request_parser<http::buffer_body>> put_parser,
        std::shared_ptr<clipqs::transfer::HttpsUploadHandle> upload,
        std::shared_ptr<std::vector<std::uint8_t>> chunk_buf,
        std::shared_ptr<void> stream_guard,
        unsigned ver,
        bool ka) {
        if (aborted_.load(std::memory_order_acquire)) {
            if (upload->writer) upload->writer->abort();
            int st = 403;
            std::string code, msg;
            ctx_->coordinator.complete_https_upload(
                upload->transfer_id, upload->item_id, std::move(upload->writer), st, code, msg);
            return;
        }
        put_parser->get().body().data = chunk_buf->data();
        put_parser->get().body().size = chunk_buf->size();

        beast::get_lowest_layer(stream_).expires_after(std::chrono::seconds(30));
        auto self = shared_from_this();
        http::async_read_some(
            stream_,
            buffer_,
            *put_parser,
            [self, put_parser, upload, chunk_buf, stream_guard, ver, ka](beast::error_code ec, std::size_t) {
                if (self->aborted_.load(std::memory_order_acquire)) {
                    if (upload->writer) upload->writer->abort();
                    int st = 403;
                    std::string code, msg;
                    self->ctx_->coordinator.complete_https_upload(
                        upload->transfer_id, upload->item_id, std::move(upload->writer), st, code, msg);
                    return;
                }
                if (ec && ec != http::error::need_buffer) {
                    if (upload->writer) {
                        upload->writer->abort();
                    }
                    int st = 400;
                    std::string code, msg;
                    self->ctx_->coordinator.complete_https_upload(
                        upload->transfer_id, upload->item_id, std::move(upload->writer), st, code, msg);
                    self->send_string_response(make_error_response(
                        http::status::bad_request, ver, false,
                        "ERR_SIZE_MISMATCH", "Interrupted HTTPS upload stream"));
                    return;
                }

                if (!self->ctx_->coordinator.is_transfer_active_for_io(upload->transfer_id, upload->device_id)) {
                    if (upload->writer) {
                        upload->writer->abort();
                    }
                    int st = 403;
                    std::string code, msg;
                    self->ctx_->coordinator.complete_https_upload(
                        upload->transfer_id, upload->item_id, std::move(upload->writer), st, code, msg);
                    self->send_string_response(make_error_response(
                        http::status::forbidden, ver, false,
                        "ERR_CANCELLED", "Transfer cancelled, expired, or revoked mid-upload"));
                    return;
                }

                const std::size_t remaining = put_parser->get().body().size;
                const std::size_t written = chunk_buf->size() - remaining;
                if (written > 0 && upload->writer) {
                    std::string chunk_err;
                    if (!upload->writer->append_chunk(
                            std::span<const std::uint8_t>(chunk_buf->data(), written), chunk_err)) {
                        int st = 422;
                        std::string code, msg;
                        self->ctx_->coordinator.complete_https_upload(
                            upload->transfer_id, upload->item_id, std::move(upload->writer), st, code, msg);
                        self->send_string_response(make_error_response(
                            http::status::unprocessable_entity, ver, false,
                            "ERR_SIZE_MISMATCH", chunk_err));
                        return;
                    }
                }

                if (!put_parser->is_done()) {
                    self->read_put_chunk(put_parser, upload, chunk_buf, stream_guard, ver, ka);
                    return;
                }

                int http_status = 200;
                std::string err_code;
                std::string err_msg;
                const bool ok = self->ctx_->coordinator.complete_https_upload(
                    upload->transfer_id,
                    upload->item_id,
                    std::move(upload->writer),
                    http_status,
                    err_code,
                    err_msg);
                if (!ok) {
                    self->send_string_response(make_error_response(
                        map_http_status(http_status), ver, ka, err_code, err_msg));
                    return;
                }

                self->send_string_response(make_json_response(
                    http::status::ok,
                    ver,
                    ka,
                    {
                        {"status", "verified"},
                        {"transferId", upload->transfer_id},
                        {"itemId", upload->item_id},
                    }));
            });
    }

    void handle_streaming_get(
        const std::string& transfer_id,
        const std::string& item_id,
        const http::request<http::string_body>& req) {
        const unsigned ver = req.version();
        const bool ka = req.keep_alive();

        const auto dev_it = req.find("X-ClipQS-Device-Id");
        const auto auth_it = req.find(http::field::authorization);
        const std::string device_id = dev_it != req.end()
                                          ? std::string(dev_it->value().data(), dev_it->value().size())
                                          : "";
        const std::string bearer = auth_it != req.end()
                                       ? extract_bearer_token(std::string_view(
                                             auth_it->value().data(), auth_it->value().size()))
                                       : "";

        auto dl = ctx_->coordinator.begin_https_download(transfer_id, item_id, device_id, bearer);
        if (!dl.ok) {
            send_string_response(make_error_response(
                map_http_status(dl.http_status), ver, ka, dl.error_code, dl.error_message));
            return;
        }

        auto ifs = std::make_shared<std::ifstream>(dl.file_path, std::ios::binary);
        if (!ifs->is_open()) {
            ctx_->coordinator.finish_https_download(transfer_id, item_id, false);
            send_string_response(make_error_response(
                http::status::internal_server_error, ver, ka,
                "ERR_INTERNAL", "Failed opening staged download file"));
            return;
        }

        auto res = std::make_shared<http::response<http::buffer_body>>(http::status::ok, ver);
        res->set(http::field::server, "ClipboardQuickSend/1.0");
        res->set(http::field::content_type, dl.mime_type);
        res->set(http::field::cache_control, "no-store");
        res->set("X-Content-SHA256", dl.sha256_hex);
        res->content_length(dl.size_bytes);
        res->keep_alive(ka);

        auto sr = std::make_shared<http::response_serializer<http::buffer_body>>(*res);
        const std::size_t chunk_cap = ctx_->config.limits.streaming_chunk_bytes;
        auto buf = std::make_shared<std::vector<std::uint8_t>>(chunk_cap);
        const std::uint64_t sid = ctx_->register_http_stream(
            transfer_id, device_id, stream_.get_executor(), weak_from_this());
        auto stream_guard = std::shared_ptr<void>(nullptr, [ctx = ctx_, sid](void*) {
            if (ctx) ctx->unregister_http_stream(sid);
        });

        write_next_get_chunk(res, sr, ifs, buf, std::move(stream_guard), transfer_id, item_id, device_id, ka, true, false);
    }

    void write_next_get_chunk(
        std::shared_ptr<http::response<http::buffer_body>> res,
        std::shared_ptr<http::response_serializer<http::buffer_body>> sr,
        std::shared_ptr<std::ifstream> ifs,
        std::shared_ptr<std::vector<std::uint8_t>> buf,
        std::shared_ptr<void> stream_guard,
        std::string transfer_id,
        std::string item_id,
        std::string device_id,
        bool ka,
        bool need_chunk,
        bool reached_eof) {
        if (aborted_.load(std::memory_order_acquire) ||
            !ctx_->coordinator.is_transfer_active_for_io(transfer_id, device_id)) {
            if (ifs->is_open()) ifs->close();
            ctx_->coordinator.finish_https_download(transfer_id, item_id, false);
            do_eof();
            return;
        }
        if (need_chunk) {
            if (reached_eof) {
                res->body().data = nullptr;
                res->body().size = 0;
                res->body().more = false;
            } else {
                ifs->read(reinterpret_cast<char*>(buf->data()), static_cast<std::streamsize>(buf->size()));
                const std::streamsize n = ifs->gcount();
                reached_eof = ifs->eof() || (n <= 0);
                res->body().data = n > 0 ? buf->data() : nullptr;
                res->body().size = static_cast<std::size_t>(std::max<std::streamsize>(0, n));
                res->body().more = !reached_eof;
            }
        }

        beast::get_lowest_layer(stream_).expires_after(std::chrono::seconds(30));
        auto self = shared_from_this();
        http::async_write_some(
            stream_,
            *sr,
            [self, res, sr, ifs, buf, stream_guard, transfer_id, item_id, device_id, ka, reached_eof](beast::error_code ec, std::size_t) {
                if (self->aborted_.load(std::memory_order_acquire)) {
                    if (ifs->is_open()) ifs->close();
                    self->ctx_->coordinator.finish_https_download(transfer_id, item_id, false);
                    return;
                }
                if (ec && ec != http::error::need_buffer) {
                    if (ifs->is_open()) ifs->close();
                    self->ctx_->coordinator.finish_https_download(transfer_id, item_id, false);
                    return;
                }
                if (!sr->is_done()) {
                    const bool next_need = (ec == http::error::need_buffer) || (res->body().size == 0);
                    self->write_next_get_chunk(
                        res, sr, ifs, buf, stream_guard, transfer_id, item_id, device_id, ka, next_need, reached_eof);
                    return;
                }
                if (ifs->is_open()) ifs->close();
                self->ctx_->coordinator.finish_https_download(transfer_id, item_id, true);
                if (!ka) {
                    self->do_eof();
                } else {
                    self->read_next_header();
                }
            });
    }

    bool verify_bench_device(const http::request<http::empty_body>& hdr, std::string& out_dev) {
        const auto dev_it = hdr.find("X-ClipQS-Device-Id");
        out_dev = dev_it != hdr.end()
                      ? std::string(dev_it->value().data(), dev_it->value().size())
                      : "";
        return !out_dev.empty() && ctx_->trust_store.find_device(out_dev).has_value();
    }

    void handle_bench_seed_headers() {
        const auto& hdr = header_parser_->get();
        const unsigned ver = hdr.version();
        const bool ka = hdr.keep_alive();
        std::string dev;
        if (!verify_bench_device(hdr, dev)) {
            send_string_response(make_error_response(
                http::status::unauthorized, ver, false, "ERR_UNAUTHORIZED", "Bench seed requires trusted device"));
            return;
        }
        const auto cl_it = hdr.find(http::field::content_length);
        if (cl_it == hdr.end()) {
            send_string_response(make_error_response(
                http::status::length_required, ver, false, "ERR_SIZE_MISMATCH", "Missing Content-Length"));
            return;
        }
        std::uint64_t content_length = 0;
        try {
            const std::string cl_str(cl_it->value().data(), cl_it->value().size());
            std::size_t idx = 0;
            content_length = std::stoull(cl_str, &idx);
            if (idx != cl_str.size() || content_length == 0) throw std::runtime_error("len");
        } catch (...) {
            send_string_response(make_error_response(
                http::status::bad_request, ver, false, "ERR_SIZE_MISMATCH", "Invalid Content-Length"));
            return;
        }
        if (content_length > ctx_->config.limits.max_image_encoded_bytes) {
            send_string_response(make_error_response(
                http::status::payload_too_large, ver, false, "ERR_PAYLOAD_TOO_LARGE", "Seed exceeds 50 MiB"));
            return;
        }
        auto put_parser = std::make_shared<http::request_parser<http::buffer_body>>(std::move(*header_parser_));
        header_parser_.reset();
        put_parser->body_limit(content_length);
        auto store = std::make_shared<std::vector<std::uint8_t>>();
        store->reserve(static_cast<std::size_t>(content_length));
        auto hasher = std::make_shared<clipqs::security::IncrementalSha256>();
        auto chunk_buf = std::make_shared<std::vector<std::uint8_t>>(ctx_->config.limits.streaming_chunk_bytes);
        read_bench_seed_chunk(put_parser, store, hasher, chunk_buf, ver, ka);
    }

    void read_bench_seed_chunk(
        std::shared_ptr<http::request_parser<http::buffer_body>> put_parser,
        std::shared_ptr<std::vector<std::uint8_t>> store,
        std::shared_ptr<clipqs::security::IncrementalSha256> hasher,
        std::shared_ptr<std::vector<std::uint8_t>> chunk_buf,
        unsigned ver,
        bool ka) {
        put_parser->get().body().data = chunk_buf->data();
        put_parser->get().body().size = chunk_buf->size();
        beast::get_lowest_layer(stream_).expires_after(std::chrono::seconds(30));
        auto self = shared_from_this();
        http::async_read_some(
            stream_, buffer_, *put_parser,
            [self, put_parser, store, hasher, chunk_buf, ver, ka](beast::error_code ec, std::size_t) {
                if (ec && ec != http::error::need_buffer) {
                    self->send_string_response(make_error_response(
                        http::status::bad_request, ver, false, "ERR_SIZE_MISMATCH", "Bench seed interrupted"));
                    return;
                }
                const std::size_t written = chunk_buf->size() - put_parser->get().body().size;
                if (written > 0) {
                    store->insert(store->end(), chunk_buf->data(), chunk_buf->data() + written);
                    hasher->update(std::span<const std::uint8_t>(chunk_buf->data(), written));
                }
                if (!put_parser->is_done()) {
                    self->read_bench_seed_chunk(put_parser, store, hasher, chunk_buf, ver, ka);
                    return;
                }
                const std::string sha = hasher->finish_hex();
                const std::uint64_t bytes = store->size();
                {
                    std::lock_guard<std::mutex> lock(self->ctx_->bench_mutex);
                    self->ctx_->bench_payload = store;
                    self->ctx_->bench_payload_sha256 = sha;
                }
                self->send_string_response(make_json_response(
                    http::status::ok, ver, ka, {{"status", "seeded"}, {"bytes", bytes}, {"sha256", sha}}));
            });
    }

    void handle_bench_streaming_put() {
        const auto& hdr = header_parser_->get();
        const unsigned ver = hdr.version();
        const bool ka = hdr.keep_alive();
        std::string dev;
        if (!verify_bench_device(hdr, dev)) {
            send_string_response(make_error_response(
                http::status::unauthorized, ver, false, "ERR_UNAUTHORIZED", "Bench upload requires trusted device"));
            return;
        }
        const auto cl_it = hdr.find(http::field::content_length);
        if (cl_it == hdr.end()) {
            send_string_response(make_error_response(
                http::status::length_required, ver, false, "ERR_SIZE_MISMATCH", "Missing Content-Length"));
            return;
        }
        std::uint64_t content_length = 0;
        try {
            const std::string cl_str(cl_it->value().data(), cl_it->value().size());
            std::size_t idx = 0;
            content_length = std::stoull(cl_str, &idx);
            if (idx != cl_str.size() || content_length == 0) throw std::runtime_error("len");
        } catch (...) {
            send_string_response(make_error_response(
                http::status::bad_request, ver, false, "ERR_SIZE_MISMATCH", "Invalid Content-Length"));
            return;
        }
        if (content_length > ctx_->config.limits.max_image_encoded_bytes) {
            send_string_response(make_error_response(
                http::status::payload_too_large, ver, false, "ERR_PAYLOAD_TOO_LARGE", "Payload exceeds 50 MiB"));
            return;
        }
        const auto exp_it = hdr.find("X-Expected-SHA256");
        const std::string exp_sha = exp_it != hdr.end()
                                        ? std::string(exp_it->value().data(), exp_it->value().size())
                                        : "";
        auto put_parser = std::make_shared<http::request_parser<http::buffer_body>>(std::move(*header_parser_));
        header_parser_.reset();
        put_parser->body_limit(content_length);
        auto hasher = std::make_shared<clipqs::security::IncrementalSha256>();
        auto total = std::make_shared<std::uint64_t>(0);
        auto chunk_buf = std::make_shared<std::vector<std::uint8_t>>(ctx_->config.limits.streaming_chunk_bytes);
        read_bench_put_chunk(put_parser, hasher, total, content_length, exp_sha, chunk_buf, ver, ka);
    }

    void read_bench_put_chunk(
        std::shared_ptr<http::request_parser<http::buffer_body>> put_parser,
        std::shared_ptr<clipqs::security::IncrementalSha256> hasher,
        std::shared_ptr<std::uint64_t> total,
        std::uint64_t expected_len,
        std::string expected_sha,
        std::shared_ptr<std::vector<std::uint8_t>> chunk_buf,
        unsigned ver,
        bool ka) {
        put_parser->get().body().data = chunk_buf->data();
        put_parser->get().body().size = chunk_buf->size();
        beast::get_lowest_layer(stream_).expires_after(std::chrono::seconds(30));
        auto self = shared_from_this();
        http::async_read_some(
            stream_, buffer_, *put_parser,
            [self, put_parser, hasher, total, expected_len, expected_sha, chunk_buf, ver, ka](beast::error_code ec, std::size_t) {
                if (ec && ec != http::error::need_buffer) {
                    self->send_string_response(make_error_response(
                        http::status::bad_request, ver, false, "ERR_SIZE_MISMATCH", "Bench PUT interrupted"));
                    return;
                }
                const std::size_t written = chunk_buf->size() - put_parser->get().body().size;
                if (written > 0) {
                    hasher->update(std::span<const std::uint8_t>(chunk_buf->data(), written));
                    *total += written;
                }
                if (!put_parser->is_done()) {
                    self->read_bench_put_chunk(put_parser, hasher, total, expected_len, expected_sha, chunk_buf, ver, ka);
                    return;
                }
                if (*total != expected_len) {
                    self->send_string_response(make_error_response(
                        http::status::unprocessable_entity, ver, ka, "ERR_SIZE_MISMATCH", "Bench byte count mismatch"));
                    return;
                }
                const std::string sha = hasher->finish_hex();
                if (!expected_sha.empty() && !clipqs::security::constant_time_equal_str(sha, expected_sha)) {
                    self->send_string_response(make_error_response(
                        http::status::unprocessable_entity, ver, ka, "ERR_HASH_MISMATCH", "Bench SHA-256 mismatch"));
                    return;
                }
                self->send_string_response(make_json_response(
                    http::status::ok, ver, ka, {{"status", "verified"}, {"bytes", *total}, {"sha256", sha}}));
            });
    }

    void handle_bench_streaming_get(const std::string& raw_target, const http::request<http::string_body>& req) {
        const unsigned ver = req.version();
        const bool ka = req.keep_alive();
        const auto dev_it = req.find("X-ClipQS-Device-Id");
        const std::string dev = dev_it != req.end()
                                    ? std::string(dev_it->value().data(), dev_it->value().size())
                                    : "";
        if (dev.empty() || !ctx_->trust_store.find_device(dev).has_value()) {
            send_string_response(make_error_response(
                http::status::unauthorized, ver, false, "ERR_UNAUTHORIZED", "Bench download requires trusted device"));
            return;
        }
        std::shared_ptr<const std::vector<std::uint8_t>> snap;
        std::string sha;
        {
            std::lock_guard<std::mutex> lock(ctx_->bench_mutex);
            snap = ctx_->bench_payload;
            sha = ctx_->bench_payload_sha256;
        }
        if (!snap || snap->empty()) {
            send_string_response(make_error_response(
                http::status::conflict, ver, ka, "ERR_MALFORMED_MESSAGE", "Bench payload not seeded"));
            return;
        }
        const std::uint64_t req_bytes = parse_query_uint64(raw_target, "bytes", snap->size());
        if (req_bytes == 0 || req_bytes > snap->size()) {
            send_string_response(make_error_response(
                http::status::bad_request, ver, ka, "ERR_SIZE_MISMATCH", "Requested bytes exceed seeded payload"));
            return;
        }
        if (req_bytes < snap->size()) {
            sha = clipqs::security::sha256_hex(std::span<const std::uint8_t>(snap->data(), static_cast<std::size_t>(req_bytes)));
        }
        auto res = std::make_shared<http::response<http::buffer_body>>(http::status::ok, ver);
        res->set(http::field::server, "ClipboardQuickSend/1.0");
        res->set(http::field::content_type, "application/octet-stream");
        res->set(http::field::cache_control, "no-store");
        res->set("X-Content-SHA256", sha);
        res->content_length(req_bytes);
        res->keep_alive(ka);
        auto sr = std::make_shared<http::response_serializer<http::buffer_body>>(*res);
        write_next_bench_get_chunk(res, sr, snap, 0, static_cast<std::size_t>(req_bytes), ka, true);
    }

    void write_next_bench_get_chunk(
        std::shared_ptr<http::response<http::buffer_body>> res,
        std::shared_ptr<http::response_serializer<http::buffer_body>> sr,
        std::shared_ptr<const std::vector<std::uint8_t>> snap,
        std::size_t offset,
        std::size_t total_len,
        bool ka,
        bool need_chunk) {
        if (aborted_.load(std::memory_order_acquire)) {
            return;
        }
        if (need_chunk) {
            if (offset >= total_len) {
                res->body().data = nullptr;
                res->body().size = 0;
                res->body().more = false;
            } else {
                const std::size_t chunk_cap = ctx_->config.limits.streaming_chunk_bytes;
                const std::size_t n = (std::min)(chunk_cap, total_len - offset);
                res->body().data = const_cast<std::uint8_t*>(snap->data() + offset);
                res->body().size = n;
                res->body().more = (offset + n < total_len);
                offset += n;
            }
        }
        beast::get_lowest_layer(stream_).expires_after(std::chrono::seconds(30));
        auto self = shared_from_this();
        http::async_write_some(
            stream_, *sr,
            [self, res, sr, snap, offset, total_len, ka](beast::error_code ec, std::size_t) {
                if (self->aborted_.load(std::memory_order_acquire) || (ec && ec != http::error::need_buffer)) {
                    return;
                }
                if (!sr->is_done()) {
                    const bool next_need = (ec == http::error::need_buffer) || (res->body().size == 0);
                    self->write_next_bench_get_chunk(res, sr, snap, offset, total_len, ka, next_need);
                    return;
                }
                if (!ka) {
                    self->do_eof();
                } else {
                    self->read_next_header();
                }
            });
    }

    void handle_delete_transfer(
        const std::string& transfer_id,
        const http::request<http::string_body>& req) {
        const auto dev_it = req.find("X-ClipQS-Device-Id");
        const auto auth_it = req.find(http::field::authorization);
        const std::string device_id = dev_it != req.end()
                                          ? std::string(dev_it->value().data(), dev_it->value().size())
                                          : "";
        const std::string bearer = auth_it != req.end()
                                       ? extract_bearer_token(std::string_view(
                                             auth_it->value().data(), auth_it->value().size()))
                                       : "";

        std::string err_code;
        std::string err_msg;
        if (!ctx_->coordinator.handle_http_delete_transfer(
                transfer_id, device_id, bearer, err_code, err_msg)) {
            send_string_response(make_error_response(
                http::status::forbidden, req.version(), req.keep_alive(), err_code, err_msg));
            return;
        }
        send_string_response(make_json_response(
            http::status::ok,
            req.version(),
            req.keep_alive(),
            {{"status", "deleted"}, {"transferId", transfer_id}}));
    }

    void send_string_response(http::response<http::string_body> res) {
        auto sp = std::make_shared<http::response<http::string_body>>(std::move(res));
        const bool close = !sp->keep_alive();
        beast::get_lowest_layer(stream_).expires_after(std::chrono::seconds(15));
        auto self = shared_from_this();
        http::async_write(stream_, *sp, [self, sp, close](beast::error_code ec, std::size_t) {
            if (ec || close) {
                self->do_eof();
                return;
            }
            self->read_next_header();
        });
    }

    void do_eof() {
        beast::get_lowest_layer(stream_).expires_after(std::chrono::seconds(5));
        auto self = shared_from_this();
        stream_.async_shutdown([self](beast::error_code) {});
    }

    beast::ssl_stream<beast::tcp_stream> stream_;
    std::shared_ptr<ServerSharedContext> ctx_;
    std::shared_ptr<ConnectionSlot> slot_;
    beast::flat_buffer buffer_;
    std::unique_ptr<http::request_parser<http::empty_body>> header_parser_;
    std::atomic<bool> aborted_{false};
};

void ServerSharedContext::abort_streams_for_transfer(std::string_view transfer_id) {
    std::vector<ActiveHttpStream> matches;
    {
        std::lock_guard<std::mutex> lock(streams_mutex);
        for (const auto& s : active_streams) {
            if (s.transfer_id == transfer_id) {
                matches.push_back(s);
            }
        }
    }
    for (const auto& m : matches) {
        asio::post(m.exec, [wp = m.session]() {
            if (auto sp = wp.lock()) {
                sp->force_abort_io();
            }
        });
    }
}

void ServerSharedContext::abort_streams_for_device(std::string_view device_id) {
    std::vector<ActiveHttpStream> matches;
    {
        std::lock_guard<std::mutex> lock(streams_mutex);
        for (const auto& s : active_streams) {
            if (s.device_id == device_id) {
                matches.push_back(s);
            }
        }
    }
    for (const auto& m : matches) {
        asio::post(m.exec, [wp = m.session]() {
            if (auto sp = wp.lock()) {
                sp->force_abort_io();
            }
        });
    }
}

void ServerSharedContext::abort_all_streams() {
    std::vector<ActiveHttpStream> matches;
    {
        std::lock_guard<std::mutex> lock(streams_mutex);
        matches = active_streams;
    }
    for (const auto& m : matches) {
        asio::post(m.exec, [wp = m.session]() {
            if (auto sp = wp.lock()) {
                sp->force_abort_io();
            }
        });
    }
}

struct TlsServer::Impl {
    std::shared_ptr<ServerSharedContext> shared;
    // Construct ssl_ctx BEFORE ioc so ~Impl() destroys ioc (and all live ssl::stream sessions) BEFORE ~ssl_ctx().
    ssl::context ssl_ctx{ssl::context::tlsv12_server};
    asio::io_context ioc;
    tcp::acceptor acceptor{ioc};
    asio::steady_timer tick_timer{ioc};
    std::vector<std::thread> threads;
    std::atomic<bool> running{false};
    std::uint16_t actual_port = 0;

    Impl(
        clipqs::security::TrustStore& ts,
        clipqs::transfer::TransferCoordinator& coord,
        const TlsServerConfig& cfg)
        : shared(std::make_shared<ServerSharedContext>(ts, coord, cfg)),
          ioc(cfg.io_threads > 0 ? cfg.io_threads : 2) {}

    void do_accept() {
        if (!running.load()) {
            return;
        }
        acceptor.async_accept(
            asio::make_strand(ioc),
            [this](beast::error_code ec, tcp::socket socket) {
                if (!running.load()) {
                    return;
                }
                if (!ec) {
                    beast::error_code opt_ec;
                    const auto remote_ep = socket.remote_endpoint(opt_ec);
                    if (opt_ec || !is_lan_peer_address(remote_ep.address()) ||
                        shared->active_connections.load(std::memory_order_relaxed) >= kMaxConcurrentConnections) {
                        socket.close(opt_ec);
                    } else {
                        socket.set_option(tcp::no_delay(true), opt_ec);
                        auto slot = std::make_shared<ConnectionSlot>(shared);
                        std::make_shared<HttpSession>(std::move(socket), ssl_ctx, shared, std::move(slot))->run();
                    }
                }
                do_accept();
            });
    }

    void schedule_tick() {
        if (!running.load()) {
            return;
        }
        tick_timer.expires_after(std::chrono::seconds(1));
        tick_timer.async_wait([this](beast::error_code ec) {
            if (ec || !running.load()) {
                return;
            }
            shared->coordinator.tick_timeouts();
            schedule_tick();
        });
    }
};

TlsServer::TlsServer(
    clipqs::security::TrustStore& trust_store,
    clipqs::transfer::TransferCoordinator& coordinator,
    const TlsServerConfig& config)
    : impl_(std::make_unique<Impl>(trust_store, coordinator, config)) {}

TlsServer::~TlsServer() {
    stop();
}

void TlsServer::set_pairing_approval_callback(clipqs::security::PairingApprovalCallback cb) {
    std::lock_guard<std::mutex> lock(impl_->shared->cb_mutex);
    impl_->shared->pairing_approval_cb = std::move(cb);
}

void TlsServer::set_pairing_completed_callback(
    std::function<void(bool accepted, std::string_view device_name)> cb) {
    std::lock_guard<std::mutex> lock(impl_->shared->cb_mutex);
    impl_->shared->pairing_completed_cb = std::move(cb);
}

bool TlsServer::start(std::string& out_error) {
    if (impl_->running.load()) {
        return true;
    }

    const auto id_opt = impl_->shared->trust_store.get_identity();
    if (!id_opt.has_value()) {
        out_error = "ServerIdentity must be initialized before starting TlsServer";
        return false;
    }

    try {
        auto& ssl_ctx = impl_->ssl_ctx;
        ssl_ctx.set_options(
            ssl::context::default_workarounds |
            ssl::context::no_sslv2 |
            ssl::context::no_sslv3 |
            ssl::context::no_tlsv1 |
            ssl::context::no_tlsv1_1 |
            ssl::context::single_dh_use);

        // Enforce TLS 1.2 minimum while preferring TLS 1.3 via OpenSSL 3.6.
        SSL_CTX_set_min_proto_version(ssl_ctx.native_handle(), TLS1_2_VERSION);
        SSL_CTX_set_options(ssl_ctx.native_handle(), SSL_OP_NO_COMPRESSION);

        ssl_ctx.use_certificate_chain(
            asio::buffer(id_opt->cert_pem.data(), id_opt->cert_pem.size()));
        ssl_ctx.use_private_key(
            asio::buffer(id_opt->key_pem.data(), id_opt->key_pem.size()),
            ssl::context::pem);

        const auto addr = asio::ip::make_address(impl_->shared->config.bind_address);
        auto try_bind = [&](std::uint16_t port) -> bool {
            beast::error_code ec;
            impl_->acceptor.open(addr.is_v6() ? tcp::v6() : tcp::v4(), ec);
            if (ec) return false;
            impl_->acceptor.set_option(asio::socket_base::reuse_address(true), ec);
            impl_->acceptor.bind(tcp::endpoint(addr, port), ec);
            if (ec) {
                impl_->acceptor.close(ec);
                return false;
            }
            impl_->acceptor.listen(asio::socket_base::max_listen_connections, ec);
            if (ec) {
                impl_->acceptor.close(ec);
                return false;
            }
            impl_->actual_port = impl_->acceptor.local_endpoint(ec).port();
            return !ec && impl_->actual_port != 0;
        };

        if (!try_bind(impl_->shared->config.port)) {
            if (!impl_->shared->config.allow_ephemeral_fallback || !try_bind(0)) {
                out_error = "Failed to bind TLS listener port " +
                            std::to_string(impl_->shared->config.port);
                return false;
            }
        }

        std::weak_ptr<ServerSharedContext> weak_ctx = impl_->shared;
        impl_->shared->coordinator.set_stream_abort_callbacks(
            [weak_ctx](std::string_view transfer_id) {
                if (auto c = weak_ctx.lock()) {
                    c->abort_streams_for_transfer(transfer_id);
                }
            },
            [weak_ctx](std::string_view device_id) {
                if (auto c = weak_ctx.lock()) {
                    c->abort_streams_for_device(device_id);
                }
            });

        impl_->running.store(true);
        impl_->do_accept();
        impl_->schedule_tick();

        const int count = (std::max)(1, impl_->shared->config.io_threads);
        impl_->threads.reserve(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i) {
            impl_->threads.emplace_back([this]() {
                impl_->ioc.run();
            });
        }
        return true;
    } catch (const std::exception& e) {
        out_error = std::string("TlsServer::start exception: ") + e.what();
        stop();
        return false;
    }
}

void TlsServer::stop() {
    impl_->shared->coordinator.set_stream_abort_callbacks({}, {});
    if (!impl_->running.exchange(false)) {
        return;
    }
    beast::error_code ec;
    impl_->tick_timer.cancel();
    impl_->acceptor.close(ec);
    impl_->shared->abort_all_streams();
    for (int i = 0; i < 40; ++i) {
        std::size_t rem = 0;
        {
            std::lock_guard<std::mutex> lk(impl_->shared->streams_mutex);
            rem = impl_->shared->active_streams.size();
        }
        if (rem == 0) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    impl_->ioc.stop();
    for (auto& t : impl_->threads) {
        if (t.joinable()) {
            t.join();
        }
    }
    impl_->threads.clear();
    impl_->shared->join_all_pair_workers();
    impl_->ioc.restart();
}

bool TlsServer::is_running() const {
    return impl_->running.load();
}

std::uint16_t TlsServer::bound_port() const {
    return impl_->actual_port;
}

std::shared_ptr<const std::vector<std::uint8_t>> TlsServer::get_bench_payload() const {
    std::lock_guard<std::mutex> lock(impl_->shared->bench_mutex);
    return impl_->shared->bench_payload;
}

std::size_t TlsServer::max_outbound_ws_queue_bytes() const {
    return impl_->shared->bench_ws_queue_hwm.load(std::memory_order_relaxed);
}

void TlsServer::reset_bench_metrics() {
    impl_->shared->bench_ws_queue_hwm.store(0, std::memory_order_relaxed);
}

}  // namespace clipqs::transport
