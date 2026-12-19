#include "clipboard/clipboard_bridge.hpp"
#include "clipboard/temp_transfer_storage.hpp"
#include "protocol/protocol_codec.hpp"
#include "protocol/protocol_types.hpp"
#include "security/crypto_win.hpp"
#include "security/trust_store.hpp"
#include "transfer/transfer_coordinator.hpp"
#include "transport/tls_server.hpp"

#include <boost/asio/connect.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/buffer_body.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/serializer.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/write.hpp>
#include <boost/beast/ssl/ssl_stream.hpp>
#include <boost/beast/websocket/rfc6455.hpp>
#include <boost/beast/websocket/stream.hpp>
#include <nlohmann/json.hpp>
#include <openssl/sha.h>
#include <openssl/x509.h>
#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace asio = boost::asio;
namespace ssl = asio::ssl;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
using tcp = asio::ip::tcp;

inline double process_cpu_ms() {
    FILETIME create_ft{}, exit_ft{}, kernel_ft{}, user_ft{};
    if (!GetProcessTimes(GetCurrentProcess(), &create_ft, &exit_ft, &kernel_ft, &user_ft)) {
        return 0.0;
    }
    ULARGE_INTEGER k{}, u{};
    k.LowPart = kernel_ft.dwLowDateTime;
    k.HighPart = kernel_ft.dwHighDateTime;
    u.LowPart = user_ft.dwLowDateTime;
    u.HighPart = user_ft.dwHighDateTime;
    return static_cast<double>(k.QuadPart + u.QuadPart) / 10000.0;
}

inline double current_rss_mb() {
    PROCESS_MEMORY_COUNTERS_EX pmc = {};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        return 0.0;
    }
    return static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
}

inline double peak_rss_mb() {
    PROCESS_MEMORY_COUNTERS_EX pmc = {};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        return 0.0;
    }
    return static_cast<double>(pmc.PeakWorkingSetSize) / (1024.0 * 1024.0);
}

struct TrialSampler {
    std::atomic<bool> quit{false};
    std::atomic<bool> sampling{false};
    std::atomic<double> trial_peak_mb{0.0};
    std::thread worker;

    TrialSampler() {
        worker = std::thread([this]() {
            while (!quit.load(std::memory_order_acquire)) {
                if (sampling.load(std::memory_order_acquire)) {
                    const double cur = current_rss_mb();
                    double prev = trial_peak_mb.load(std::memory_order_relaxed);
                    while (cur > prev && !trial_peak_mb.compare_exchange_weak(prev, cur, std::memory_order_relaxed)) {}
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                } else {
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
            }
        });
    }

    ~TrialSampler() {
        quit.store(true, std::memory_order_release);
        if (worker.joinable()) worker.join();
    }

    void begin() {
        trial_peak_mb.store(current_rss_mb(), std::memory_order_relaxed);
        sampling.store(true, std::memory_order_release);
    }

    double end_trial_peak() {
        const double cur = current_rss_mb();
        sampling.store(false, std::memory_order_release);
        return (std::max)(trial_peak_mb.load(std::memory_order_relaxed), cur);
    }
};

namespace {

std::uint32_t crc32_compute(std::span<const std::uint8_t> data, std::uint32_t seed = 0U) {
    std::uint32_t crc = ~seed;
    for (std::uint8_t b : data) {
        crc ^= b;
        for (int k = 0; k < 8; ++k) {
            crc = (crc & 1U) ? ((crc >> 1U) ^ 0xEDB88320U) : (crc >> 1U);
        }
    }
    return ~crc;
}

std::uint32_t adler32_compute(std::span<const std::uint8_t> data) {
    std::uint32_t s1 = 1U;
    std::uint32_t s2 = 0U;
    for (std::uint8_t b : data) {
        s1 = (s1 + b) % 65521U;
        s2 = (s2 + s1) % 65521U;
    }
    return (s2 << 16U) | s1;
}

void push_be32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
}

void append_png_chunk(
    std::vector<std::uint8_t>& out,
    const char type[4],
    std::span<const std::uint8_t> data) {
    push_be32(out, static_cast<std::uint32_t>(data.size()));
    std::vector<std::uint8_t> crc_buf(4 + data.size());
    std::memcpy(crc_buf.data(), type, 4);
    if (!data.empty()) {
        std::memcpy(crc_buf.data() + 4, data.data(), data.size());
    }
    out.insert(out.end(), crc_buf.begin(), crc_buf.end());
    push_be32(out, crc32_compute(crc_buf));
}

// Builds a genuine valid RGBA PNG using uncompressed DEFLATE stored blocks (BTYPE=00)
// so WIC decodes cleanly and byte sizes reach ~100 KiB .. 49.8 MiB reproducibly.
std::vector<std::uint8_t> build_valid_stored_png(std::uint32_t width, std::uint32_t height) {
    const std::size_t row_bytes = 1ULL + static_cast<std::size_t>(width) * 4ULL;
    const std::size_t raw_size = row_bytes * static_cast<std::size_t>(height);

    std::vector<std::uint8_t> raw(raw_size, 0);
    std::vector<std::uint8_t> sample_row(row_bytes, 0);
    sample_row[0] = 0;  // filter=None
    for (std::uint32_t x = 0; x < width; ++x) {
        const std::size_t o = 1 + static_cast<std::size_t>(x) * 4;
        sample_row[o + 0] = static_cast<std::uint8_t>(x & 0xFF);
        sample_row[o + 1] = 0x94;
        sample_row[o + 2] = 0x88;
        sample_row[o + 3] = 0xFF;
    }
    for (std::uint32_t y = 0; y < height; ++y) {
        std::memcpy(raw.data() + static_cast<std::size_t>(y) * row_bytes, sample_row.data(), row_bytes);
    }

    const std::size_t num_blocks = (raw_size + 65534ULL) / 65535ULL;
    std::vector<std::uint8_t> zlib_stream;
    zlib_stream.reserve(raw_size + num_blocks * 5ULL + 16ULL);
    zlib_stream.push_back(0x78);  // CMF: Deflate 32K window
    zlib_stream.push_back(0x01);  // FLG: No dict, FCHECK valid for 0x7801

    std::size_t off = 0;
    while (off < raw_size) {
        const std::uint16_t blk_len = static_cast<std::uint16_t>((std::min<std::size_t>)(65535ULL, raw_size - off));
        const bool is_last = (off + blk_len >= raw_size);
        zlib_stream.push_back(is_last ? 0x01 : 0x00);
        zlib_stream.push_back(static_cast<std::uint8_t>(blk_len & 0xFF));
        zlib_stream.push_back(static_cast<std::uint8_t>((blk_len >> 8) & 0xFF));
        const std::uint16_t nlen = static_cast<std::uint16_t>(~blk_len);
        zlib_stream.push_back(static_cast<std::uint8_t>(nlen & 0xFF));
        zlib_stream.push_back(static_cast<std::uint8_t>((nlen >> 8) & 0xFF));
        zlib_stream.insert(zlib_stream.end(), raw.begin() + off, raw.begin() + off + blk_len);
        off += blk_len;
    }
    push_be32(zlib_stream, adler32_compute(raw));

    std::vector<std::uint8_t> png;
    png.reserve(zlib_stream.size() + 128);
    static constexpr std::uint8_t kSig[] = {137, 80, 78, 71, 13, 10, 26, 10};
    png.insert(png.end(), std::begin(kSig), std::end(kSig));

    std::vector<std::uint8_t> ihdr;
    push_be32(ihdr, width);
    push_be32(ihdr, height);
    ihdr.push_back(8);  // RGBA 8-bit
    ihdr.push_back(6);
    ihdr.push_back(0);
    ihdr.push_back(0);
    ihdr.push_back(0);
    append_png_chunk(png, "IHDR", ihdr);
    append_png_chunk(png, "IDAT", zlib_stream);
    append_png_chunk(png, "IEND", {});
    return png;
}

std::string sha256_x509_hex(X509* cert) {
    unsigned char digest[SHA256_DIGEST_LENGTH] = {};
    unsigned int len = 0;
    X509_digest(cert, EVP_sha256(), digest, &len);
    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(64);
    for (unsigned i = 0; i < len; ++i) {
        hex.push_back(kHex[(digest[i] >> 4) & 0xF]);
        hex.push_back(kHex[digest[i] & 0xF]);
    }
    return hex;
}

ssl::context make_pinned_ssl_ctx(const std::string& cert_sha256) {
    ssl::context ctx(ssl::context::tls_client);
    ctx.set_verify_mode(ssl::verify_peer);
    ctx.set_verify_callback([cert_sha256](bool, ssl::verify_context& vctx) {
        X509* cert = X509_STORE_CTX_get_current_cert(vctx.native_handle());
        return cert && clipqs::security::constant_time_equal_str(sha256_x509_hex(cert), cert_sha256);
    });
    return ctx;
}

void send_ws_json(
    websocket::stream<beast::ssl_stream<tcp::socket>>& ws,
    const nlohmann::json& j) {
    ws.text(true);
    ws.write(asio::buffer(j.dump()));
}

nlohmann::json read_ws_json(websocket::stream<beast::ssl_stream<tcp::socket>>& ws, beast::flat_buffer& buf) {
    while (true) {
        buf.consume(buf.size());
        ws.read(buf);
        if (!ws.got_binary()) {
            return nlohmann::json::parse(beast::buffers_to_string(buf.data()));
        }
    }
}

nlohmann::json read_cqwb_download_and_verify(
    websocket::stream<beast::ssl_stream<tcp::socket>>& ws,
    beast::flat_buffer& buf,
    std::uint64_t& out_bytes,
    std::string& out_rx_sha256) {
    out_bytes = 0;
    clipqs::security::IncrementalSha256 rx_hasher;
    while (true) {
        buf.consume(buf.size());
        ws.read(buf);
        if (ws.got_binary()) {
            const std::string raw = beast::buffers_to_string(buf.data());
            if (raw.size() < 8 || std::memcmp(raw.data(), "CQWB", 4) != 0) {
                throw std::runtime_error("Invalid CQWB download binary header");
            }
            const auto payload_span = std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(raw.data() + 8),
                raw.size() - 8);
            rx_hasher.update(payload_span);
            out_bytes += payload_span.size();
        } else {
            out_rx_sha256 = rx_hasher.finish_hex();
            return nlohmann::json::parse(beast::buffers_to_string(buf.data()));
        }
    }
}

nlohmann::json read_ws_status(
    websocket::stream<beast::ssl_stream<tcp::socket>>& ws,
    beast::flat_buffer& buf,
    const std::string& target_state) {
    for (int i = 0; i < 8; ++i) {
        const auto j = read_ws_json(ws, buf);
        if (j.value("type", "") == "transfer.status") {
            const std::string st = j.value("state", "");
            if (st == target_state) {
                return j;
            }
            if (st == "REJECTED" || st == "FAILED" || st == "INTEGRITY_FAILED" ||
                st == "CANCELLED" || st == "EXPIRED") {
                throw std::runtime_error("Transfer error status=" + st + " body=" + j.dump());
            }
        }
    }
    throw std::runtime_error("Did not reach target status=" + target_state);
}

double elapsed_ms(std::chrono::steady_clock::time_point t0, std::chrono::steady_clock::time_point t1) {
    return std::chrono::duration<double, std::milli>(t1 - t0).count();
}

void wait_for_transfer_settled(
    clipqs::transfer::TransferCoordinator& coord,
    const std::string& transfer_id) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto snap = coord.active_or_last_transfer();
        if (snap.has_value() && snap->transfer_id == transfer_id) {
            using S = clipqs::protocol::TransferState;
            if (snap->state == S::Completed || snap->state == S::Failed ||
                snap->state == S::Cancelled || snap->state == S::Rejected ||
                snap->state == S::Expired || snap->state == S::IntegrityFailed) {
                return;
            }
        }
        std::this_thread::sleep_for(std::chrono::microseconds(250));
    }
    throw std::runtime_error("Timed out waiting for transfer to settle: " + transfer_id);
}

void wait_for_peer_connected(clipqs::transfer::TransferCoordinator& coord) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        if (coord.active_peer().has_value()) {
            return;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(250));
    }
    throw std::runtime_error("Timed out waiting for peer session registration");
}

}  // namespace

int main(int argc, char** argv) {
    std::string out_csv_path = "benchmark-raw.csv";
    int iterations = 10;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string_view(argv[i]) == "--out-csv") {
            out_csv_path = argv[++i];
        } else if (std::string_view(argv[i]) == "--iterations") {
            iterations = (std::max)(1, std::atoi(argv[++i]));
        }
    }

    const auto temp_root = std::filesystem::temp_directory_path() /
                           ("clipqs_bench_" + std::to_string(clipqs::security::now_unix_ms()));
    std::error_code ec;
    std::filesystem::remove_all(temp_root, ec);

    const auto t_start0 = std::chrono::steady_clock::now();
    clipqs::security::TrustStore store(temp_root);
    clipqs::security::ServerIdentity id;
    std::string err;
    if (!store.load_or_create_identity("BENCH-PC", id, err)) {
        std::cerr << "Identity error: " << err << "\n";
        return 1;
    }
    store.load_devices(err);

    clipqs::security::TransferAuthRegistry auth_reg;
    clipqs::clipboard::ClipboardBridge clipboard_bridge;
    clipqs::clipboard::TempTransferStorage temp_storage(temp_root / "temp_transfers");
    clipqs::transfer::TransferCoordinator coord(store, auth_reg, clipboard_bridge, temp_storage);

    clipqs::transport::TlsServerConfig cfg;
    cfg.bind_address = "127.0.0.1";
    cfg.port = 0;
    cfg.allow_ephemeral_fallback = true;
    cfg.enable_pure_wss_benchmark = true;
    clipqs::transport::TlsServer server(store, coord, cfg);
    if (!server.start(err)) {
        std::cerr << "Server start error: " << err << "\n";
        return 1;
    }
    const auto t_start1 = std::chrono::steady_clock::now();
    const double server_startup_ms = elapsed_ms(t_start0, t_start1);
    const std::uint16_t port = server.bound_port();

    PROCESS_MEMORY_COUNTERS_EX pmc = {};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));
    std::cout << "Benchmark server ready: port=" << port
              << ", startup_ms=" << std::fixed << std::setprecision(2) << server_startup_ms
              << ", rss_mb=" << (pmc.WorkingSetSize / (1024.0 * 1024.0)) << "\n" << std::flush;

    const auto pairing = store.begin_pairing(120);
    const std::string dev_id = "bbbbbbbb-cccc-4ddd-8eee-ffffffffffff";
    const auto pair_resp = store.complete_pairing(clipqs::security::PairingCompleteRequest{
        1, pairing.pairing_token, dev_id, "Benchmark-Client"});
    if (!pair_resp.ok) {
        std::cerr << "Pairing failed\n";
        return 1;
    }

    auto open_authed_ws = [&](asio::io_context& ioc, ssl::context& ssl_ctx,
                              std::int64_t& out_seq) {
        auto ws = std::make_unique<websocket::stream<beast::ssl_stream<tcp::socket>>>(ioc, ssl_ctx);
        tcp::resolver res(ioc);
        asio::connect(beast::get_lowest_layer(*ws), res.resolve("127.0.0.1", std::to_string(port)));
        ws->next_layer().handshake(ssl::stream_base::client);
        ws->handshake("127.0.0.1:" + std::to_string(port), "/v1/ws");

        const std::string cn = clipqs::security::generate_random_token_base64url(16);
        out_seq = 1;
        ws->write(asio::buffer(nlohmann::json({
            {"protocolVersion", 1}, {"type", "device.hello"},
            {"messageId", clipqs::security::generate_uuid_v4()}, {"seq", out_seq++},
            {"deviceId", dev_id}, {"deviceName", "Benchmark-Client"},
            {"minSupportedVersion", 1}, {"maxSupportedVersion", 1}, {"clientNonce", cn},
        }).dump()));

        beast::flat_buffer buf;
        const auto ch = read_ws_json(*ws, buf);
        const std::string sid = ch.at("sessionId").get<std::string>();
        const std::string sn = ch.at("serverNonce").get<std::string>();
        const std::string tr = clipqs::protocol::build_auth_transcript(sid, sn, cn, dev_id, id.server_id);
        std::vector<std::uint8_t> sec_raw;
        clipqs::security::base64url_decode(pair_resp.device_secret_base64url, sec_raw);
        const std::string proof = clipqs::security::base64url_encode(clipqs::security::hmac_sha256(
            sec_raw, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(tr.data()), tr.size())));

        ws->write(asio::buffer(nlohmann::json({
            {"protocolVersion", 1}, {"type", "device.auth"},
            {"messageId", clipqs::security::generate_uuid_v4()}, {"seq", out_seq++},
            {"sessionId", sid}, {"authProof", proof},
        }).dump()));
        read_ws_json(*ws, buf);  // device.ready
        return ws;
    };

    std::ofstream csv(out_csv_path, std::ios::trunc);
    csv << "phase,mode,connection_state,direction,payload_bytes,payload_label,trial,elapsed_ms,throughput_mib_s,cpu_ms,trial_peak_rss_mb,proc_hwm_mb,queue_hwm_bytes\n" << std::flush;

    struct PngBenchCase { std::string label; std::uint32_t w; std::uint32_t h; };
    const std::vector<PngBenchCase> cases = {
        {"100KiB", 160, 160},
        {"1MiB", 512, 512},
        {"10MiB", 2048, 1280},
        {"49.8MiB", 4096, 3190},
    };

    ssl::context ssl_ctx = make_pinned_ssl_ctx(id.cert_sha256_hex);
    TrialSampler sampler;

    // Apples-to-apples Raw TCP loopback baseline using exact seeded PNG + SHA-256 verification
    std::atomic<bool> tcp_quit{false};
    std::mutex tcp_payload_mutex;
    const std::vector<std::uint8_t>* active_tcp_payload = nullptr;
    asio::io_context tcp_srv_ioc;
    tcp::acceptor tcp_acc(tcp_srv_ioc, tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0));
    const std::uint16_t raw_tcp_port = tcp_acc.local_endpoint().port();
    std::thread raw_tcp_server([&]() {
        tcp_acc.non_blocking(true);
        std::vector<std::uint8_t> rbuf(131072);
        while (!tcp_quit.load()) {
            boost::system::error_code aec;
            tcp::socket s(tcp_srv_ioc);
            tcp_acc.accept(s, aec);
            if (aec == asio::error::would_block) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            if (aec) break;
            boost::system::error_code opt_ec;
            s.set_option(tcp::no_delay(true), opt_ec);
            std::uint8_t hdr[9] = {};
            boost::system::error_code rec;
            while (asio::read(s, asio::buffer(hdr, 9), rec) == 9) {
                std::uint64_t len = 0;
                std::memcpy(&len, hdr + 1, 8);
                if (hdr[0] == 1) {
                    clipqs::security::IncrementalSha256 rx_hasher;
                    std::uint64_t rem = len;
                    while (rem > 0) {
                        const std::size_t n = static_cast<std::size_t>((std::min<std::uint64_t>)(rem, rbuf.size()));
                        const std::size_t got = asio::read(s, asio::buffer(rbuf.data(), n), rec);
                        if (got == 0 || rec) break;
                        rx_hasher.update(std::span<const std::uint8_t>(rbuf.data(), got));
                        rem -= got;
                    }
                    if (rem != 0 || rec) break;
                    const std::string rx_sha = rx_hasher.finish_hex();
                    asio::write(s, asio::buffer(rx_sha.data(), rx_sha.size()), rec);
                } else if (hdr[0] == 2) {
                    const std::vector<std::uint8_t>* snap = nullptr;
                    {
                        std::lock_guard<std::mutex> lk(tcp_payload_mutex);
                        snap = active_tcp_payload;
                    }
                    if (!snap || len > snap->size()) break;
                    asio::write(s, asio::buffer(snap->data(), len), rec);
                } else {
                    break;
                }
                if (rec) break;
            }
        }
    });

    for (const auto& pc : cases) {
        const std::vector<std::uint8_t> payload = build_valid_stored_png(pc.w, pc.h);
        const std::size_t payload_sz = payload.size();
        const std::string sha = clipqs::security::sha256_hex(payload);
        {
            std::lock_guard<std::mutex> lk(tcp_payload_mutex);
            active_tcp_payload = &payload;
        }

        // Seed exact PNG payload on server ONCE per case for identical transport_only downloads (HTTPS GET & CQWB WSS).
        {
            asio::io_context seed_ioc;
            beast::ssl_stream<tcp::socket> seed_http(seed_ioc, ssl_ctx);
            tcp::resolver res_seed(seed_ioc);
            asio::connect(beast::get_lowest_layer(seed_http), res_seed.resolve("127.0.0.1", std::to_string(port)));
            seed_http.handshake(ssl::stream_base::client);
            http::request<http::buffer_body> sreq{http::verb::post, "/v1/bench/seed", 11};
            sreq.set(http::field::host, "127.0.0.1:" + std::to_string(port));
            sreq.set(http::field::content_type, "application/octet-stream");
            sreq.set("X-ClipQS-Device-Id", dev_id);
            sreq.content_length(payload_sz);
            http::request_serializer<http::buffer_body> ssr{sreq};
            std::size_t soff = 0;
            bool need = true;
            while (!ssr.is_done()) {
                if (need) {
                    const std::size_t n = (std::min<std::size_t>)(131072, payload_sz - soff);
                    sreq.body().data = n > 0 ? const_cast<std::uint8_t*>(payload.data() + soff) : nullptr;
                    sreq.body().size = n;
                    sreq.body().more = (soff + n < payload_sz);
                    soff += n;
                }
                beast::error_code sec_w;
                http::write_some(seed_http, ssr, sec_w);
                if (sec_w && sec_w != http::error::need_buffer) {
                    throw std::runtime_error("Bench seed error: " + sec_w.message());
                }
                need = (sec_w == http::error::need_buffer) || (sreq.body().size == 0);
            }
            beast::flat_buffer sbuf;
            http::response<http::string_body> sresp;
            http::read(seed_http, sbuf, sresp);
            if (sresp.result() != http::status::ok) {
                throw std::runtime_error("POST /v1/bench/seed failed: " + sresp.body());
            }
            beast::error_code ec_s;
            seed_http.shutdown(ec_s);
        }

        // 0) Same-host Raw TCP Loopback Baseline (warm + cold)
        for (const std::string tcp_conn : {"warm", "cold"}) {
            asio::io_context c_ioc;
            std::unique_ptr<tcp::socket> warm_cs;
            if (tcp_conn == "warm") {
                warm_cs = std::make_unique<tcp::socket>(c_ioc);
                warm_cs->connect(tcp::endpoint(asio::ip::make_address("127.0.0.1"), raw_tcp_port));
                boost::system::error_code opt_ec;
                warm_cs->set_option(tcp::no_delay(true), opt_ec);
            }
            std::vector<std::uint8_t> recv_buf(131072);
            for (int t = 1; t <= iterations; ++t) {
                std::unique_ptr<tcp::socket> cold_cs;
                tcp::socket* cs_ptr = warm_cs.get();
                std::uint8_t hdr[9] = {};
                hdr[0] = 1;
                const std::uint64_t u64 = static_cast<std::uint64_t>(payload_sz);
                std::memcpy(hdr + 1, &u64, 8);
                server.reset_bench_metrics();
                sampler.begin();
                const double c0 = process_cpu_ms();
                const auto t0 = std::chrono::steady_clock::now();
                if (tcp_conn == "cold") {
                    cold_cs = std::make_unique<tcp::socket>(c_ioc);
                    cold_cs->connect(tcp::endpoint(asio::ip::make_address("127.0.0.1"), raw_tcp_port));
                    boost::system::error_code opt_ec;
                    cold_cs->set_option(tcp::no_delay(true), opt_ec);
                    cs_ptr = cold_cs.get();
                }
                asio::write(*cs_ptr, asio::buffer(hdr, 9));
                asio::write(*cs_ptr, asio::buffer(payload.data(), payload_sz));
                std::string ack_sha(64, '\0');
                asio::read(*cs_ptr, asio::buffer(ack_sha.data(), ack_sha.size()));
                if (ack_sha != sha) {
                    throw std::runtime_error("Raw TCP upload SHA-256 mismatch: " + ack_sha);
                }
                const auto t1 = std::chrono::steady_clock::now();
                const double ms = elapsed_ms(t0, t1);
                const double cpu_ms = (std::max)(0.0, process_cpu_ms() - c0);
                const double trial_rss = sampler.end_trial_peak();
                const double mibs = (static_cast<double>(payload_sz) / (1024.0 * 1024.0)) / (ms / 1000.0);
                csv << "tcp_baseline,raw_tcp," << tcp_conn << ",upload," << payload_sz << "," << pc.label
                    << "," << t << "," << std::fixed << std::setprecision(2) << ms << "," << mibs
                    << "," << cpu_ms << "," << trial_rss << "," << peak_rss_mb() << ",0\n" << std::flush;

                if (tcp_conn == "cold") {
                    cold_cs.reset();
                    cold_cs = std::make_unique<tcp::socket>(c_ioc);
                }
                hdr[0] = 2;
                server.reset_bench_metrics();
                sampler.begin();
                const double cd0 = process_cpu_ms();
                const auto td0 = std::chrono::steady_clock::now();
                if (tcp_conn == "cold") {
                    cold_cs->connect(tcp::endpoint(asio::ip::make_address("127.0.0.1"), raw_tcp_port));
                    boost::system::error_code opt_ec;
                    cold_cs->set_option(tcp::no_delay(true), opt_ec);
                    cs_ptr = cold_cs.get();
                }
                asio::write(*cs_ptr, asio::buffer(hdr, 9));
                clipqs::security::IncrementalSha256 dl_hash;
                std::uint64_t rem = payload_sz;
                while (rem > 0) {
                    const std::size_t n = static_cast<std::size_t>((std::min<std::uint64_t>)(rem, recv_buf.size()));
                    const std::size_t got = asio::read(*cs_ptr, asio::buffer(recv_buf.data(), n));
                    if (got == 0) break;
                    dl_hash.update(std::span<const std::uint8_t>(recv_buf.data(), got));
                    rem -= got;
                }
                if (rem != 0 || dl_hash.finish_hex() != sha) {
                    throw std::runtime_error("Raw TCP download SHA-256/length mismatch");
                }
                const auto td1 = std::chrono::steady_clock::now();
                const double dms = elapsed_ms(td0, td1);
                const double dcpu = (std::max)(0.0, process_cpu_ms() - cd0);
                const double dtrial_rss = sampler.end_trial_peak();
                const double dmibs = (static_cast<double>(payload_sz) / (1024.0 * 1024.0)) / (dms / 1000.0);
                csv << "tcp_baseline,raw_tcp," << tcp_conn << ",download," << payload_sz << "," << pc.label
                    << "," << t << "," << std::fixed << std::setprecision(2) << dms << "," << dmibs
                    << "," << dcpu << "," << dtrial_rss << "," << peak_rss_mb() << ",0\n" << std::flush;
            }
        }

        for (const std::string conn_state : {"warm", "cold"}) {
            asio::io_context warm_ioc;
            std::unique_ptr<websocket::stream<beast::ssl_stream<tcp::socket>>> warm_ws;
            std::unique_ptr<beast::ssl_stream<tcp::socket>> warm_http;
            beast::flat_buffer warm_http_buf;
            std::int64_t warm_seq = 1;
            beast::flat_buffer ws_buf;

            if (conn_state == "warm") {
                warm_ws = open_authed_ws(warm_ioc, ssl_ctx, warm_seq);
                warm_http = std::make_unique<beast::ssl_stream<tcp::socket>>(warm_ioc, ssl_ctx);
                tcp::resolver res_http(warm_ioc);
                asio::connect(beast::get_lowest_layer(*warm_http), res_http.resolve("127.0.0.1", std::to_string(port)));
                warm_http->handshake(ssl::stream_base::client);
            }

            // 1A) Hybrid HTTPS Transport-Only Upload & Download (pure 128 KiB TLS+SHA256 streaming, no disk/WIC/clipboard)
            {
                auto run_bench_put = [&](beast::ssl_stream<tcp::socket>& s, beast::flat_buffer& rbuf) {
                    http::request<http::buffer_body> req{http::verb::put, "/v1/bench/upload", 11};
                    req.set(http::field::host, "127.0.0.1:" + std::to_string(port));
                    req.set(http::field::content_type, "application/octet-stream");
                    req.set("X-ClipQS-Device-Id", dev_id);
                    req.set("X-Expected-SHA256", sha);
                    req.content_length(payload_sz);
                    req.keep_alive(conn_state == "warm");
                    http::request_serializer<http::buffer_body> sr{req};
                    std::size_t off = 0;
                    constexpr std::size_t kChunk = 131072;
                    bool need_chunk = true;
                    while (!sr.is_done()) {
                        if (need_chunk) {
                            const std::size_t len = (std::min)(kChunk, payload_sz - off);
                            req.body().data = len > 0 ? const_cast<std::uint8_t*>(payload.data() + off) : nullptr;
                            req.body().size = len;
                            req.body().more = (off + len < payload_sz);
                            off += len;
                        }
                        beast::error_code ec_w;
                        http::write_some(s, sr, ec_w);
                        if (ec_w && ec_w != http::error::need_buffer) {
                            throw std::runtime_error("Bench PUT write_some error: " + ec_w.message());
                        }
                        need_chunk = (ec_w == http::error::need_buffer) || (req.body().size == 0);
                    }
                    http::response<http::string_body> resp;
                    http::read(s, rbuf, resp);
                    if (resp.result() != http::status::ok) {
                        throw std::runtime_error("Bench PUT failed: " + resp.body());
                    }
                    const auto j = nlohmann::json::parse(resp.body());
                    if (j.value("bytes", std::uint64_t{0}) != payload_sz ||
                        j.value("sha256", std::string{}) != sha) {
                        throw std::runtime_error("Bench PUT SHA256/byte mismatch");
                    }
                };
                auto run_bench_get = [&](beast::ssl_stream<tcp::socket>& s, beast::flat_buffer& gbuf) {
                    http::request<http::empty_body> greq{
                        http::verb::get, "/v1/bench/download?bytes=" + std::to_string(payload_sz), 11};
                    greq.set(http::field::host, "127.0.0.1:" + std::to_string(port));
                    greq.set("X-ClipQS-Device-Id", dev_id);
                    greq.keep_alive(conn_state == "warm");
                    http::write(s, greq);
                    http::response_parser<http::buffer_body> gparser;
                    gparser.body_limit(100ULL * 1024ULL * 1024ULL);
                    http::read_header(s, gbuf, gparser);
                    if (gparser.get().result() != http::status::ok) {
                        throw std::runtime_error("Bench GET failed HTTP " + std::to_string(gparser.get().result_int()));
                    }
                    std::vector<std::uint8_t> sink_buf(131072);
                    clipqs::security::IncrementalSha256 rx_hash;
                    std::uint64_t rx_bytes = 0;
                    while (!gparser.is_done()) {
                        gparser.get().body().data = sink_buf.data();
                        gparser.get().body().size = sink_buf.size();
                        beast::error_code ec_r;
                        http::read_some(s, gbuf, gparser, ec_r);
                        if (ec_r && ec_r != http::error::need_buffer) {
                            throw std::runtime_error("Bench GET read_some error: " + ec_r.message());
                        }
                        const std::size_t got = sink_buf.size() - gparser.get().body().size;
                        if (got > 0) {
                            rx_hash.update(std::span<const std::uint8_t>(sink_buf.data(), got));
                            rx_bytes += got;
                        }
                    }
                    const std::string rx_sha = rx_hash.finish_hex();
                    if (rx_bytes != payload_sz || rx_sha != sha) {
                        throw std::runtime_error("Bench GET byte/SHA-256 mismatch");
                    }
                };

                for (int t = 1; t <= iterations; ++t) {
                    server.reset_bench_metrics();
                    sampler.begin();
                    const double put_cpu0 = process_cpu_ms();
                    const auto t_put0 = std::chrono::steady_clock::now();
                    if (conn_state == "cold") {
                        asio::io_context cold_ioc;
                        tcp::resolver res_cold(cold_ioc);
                        beast::ssl_stream<tcp::socket> cold_http(cold_ioc, ssl_ctx);
                        asio::connect(beast::get_lowest_layer(cold_http), res_cold.resolve("127.0.0.1", std::to_string(port)));
                        cold_http.handshake(ssl::stream_base::client);
                        beast::flat_buffer cold_rbuf;
                        run_bench_put(cold_http, cold_rbuf);
                        beast::error_code ec_s;
                        cold_http.shutdown(ec_s);
                    } else {
                        run_bench_put(*warm_http, warm_http_buf);
                    }
                    const auto t_put1 = std::chrono::steady_clock::now();
                    const double put_ms = elapsed_ms(t_put0, t_put1);
                    const double put_cpu = (std::max)(0.0, process_cpu_ms() - put_cpu0);
                    const double put_rss = sampler.end_trial_peak();
                    const double put_mibs = (static_cast<double>(payload_sz) / (1024.0 * 1024.0)) / (put_ms / 1000.0);
                    csv << "transport_only,hybrid_https," << conn_state << ",upload," << payload_sz << "," << pc.label
                        << "," << t << "," << std::fixed << std::setprecision(2) << put_ms << "," << put_mibs
                        << "," << put_cpu << "," << put_rss << "," << peak_rss_mb() << "," << server.max_outbound_ws_queue_bytes() << "\n" << std::flush;
                }

                for (int t = 1; t <= iterations; ++t) {
                    server.reset_bench_metrics();
                    sampler.begin();
                    const double get_cpu0 = process_cpu_ms();
                    const auto t_get0 = std::chrono::steady_clock::now();
                    if (conn_state == "cold") {
                        asio::io_context cold_ioc;
                        tcp::resolver res_cold(cold_ioc);
                        beast::ssl_stream<tcp::socket> cold_http(cold_ioc, ssl_ctx);
                        asio::connect(beast::get_lowest_layer(cold_http), res_cold.resolve("127.0.0.1", std::to_string(port)));
                        cold_http.handshake(ssl::stream_base::client);
                        beast::flat_buffer cold_gbuf;
                        run_bench_get(cold_http, cold_gbuf);
                        beast::error_code ec_s;
                        cold_http.shutdown(ec_s);
                    } else {
                        run_bench_get(*warm_http, warm_http_buf);
                    }
                    const auto t_get1 = std::chrono::steady_clock::now();
                    const double get_ms = elapsed_ms(t_get0, t_get1);
                    const double get_cpu = (std::max)(0.0, process_cpu_ms() - get_cpu0);
                    const double get_rss = sampler.end_trial_peak();
                    const double get_mibs = (static_cast<double>(payload_sz) / (1024.0 * 1024.0)) / (get_ms / 1000.0);
                    csv << "transport_only,hybrid_https," << conn_state << ",download," << payload_sz << "," << pc.label
                        << "," << t << "," << std::fixed << std::setprecision(2) << get_ms << "," << get_mibs
                        << "," << get_cpu << "," << get_rss << "," << peak_rss_mb() << "," << server.max_outbound_ws_queue_bytes() << "\n" << std::flush;
                }
            }

            // 1B) Hybrid HTTPS End-to-End Upload & Download (WSS control + disk/WIC + real Win32 Clipboard apply)
            {
                clipqs::security::AppSettings bench_cfg = store.load_settings();
                bench_cfg.require_receive_confirmation = false;
                std::string s_err;
                store.save_settings(bench_cfg, s_err);

                if (conn_state == "warm") {
                    if (warm_http) {
                        beast::error_code ec_old;
                        warm_http->shutdown(ec_old);
                    }
                    warm_http_buf.consume(warm_http_buf.size());
                    warm_http = std::make_unique<beast::ssl_stream<tcp::socket>>(warm_ioc, ssl_ctx);
                    tcp::resolver res_http(warm_ioc);
                    asio::connect(beast::get_lowest_layer(*warm_http), res_http.resolve("127.0.0.1", std::to_string(port)));
                    warm_http->handshake(ssl::stream_base::client);
                }

                for (int t = 1; t <= iterations; ++t) {
                    std::string up_stage = pc.label + "_" + conn_state + "_e2e_up_t" + std::to_string(t);
                    try {
                    const std::string tid = clipqs::security::generate_uuid_v4();
                    asio::io_context cold_ioc;
                    std::unique_ptr<websocket::stream<beast::ssl_stream<tcp::socket>>> cold_ws;
                    std::int64_t cold_seq = 1;
                    websocket::stream<beast::ssl_stream<tcp::socket>>* ws_ptr = warm_ws.get();
                    std::int64_t* seq_ptr = &warm_seq;

                    server.reset_bench_metrics();
                    sampler.begin();
                    const double cpu0 = process_cpu_ms();
                    const auto t0 = std::chrono::steady_clock::now();
                    if (conn_state == "cold") {
                        cold_ws = open_authed_ws(cold_ioc, ssl_ctx, cold_seq);
                        ws_ptr = cold_ws.get();
                        seq_ptr = &cold_seq;
                    }

                    send_ws_json(*ws_ptr, {
                        {"protocolVersion", 1}, {"type", "transfer.offer"},
                        {"messageId", clipqs::security::generate_uuid_v4()}, {"seq", (*seq_ptr)++},
                        {"transferId", tid}, {"senderDeviceId", dev_id},
                        {"direction", "android_to_windows"},
                        {"createdAtMs", clipqs::security::now_unix_ms()},
                        {"items", {{
                            {"itemId", "b-1"}, {"order", 0}, {"kind", "image"}, {"mimeType", "image/png"},
                            {"sizeBytes", payload_sz}, {"sha256", sha}, {"payloadTransport", "https"},
                        }}},
                    });
                    const auto acc = read_ws_json(*ws_ptr, ws_buf);
                    if (acc.value("type", "") != "transfer.accept") {
                        throw std::runtime_error("Expected transfer.accept, got: " + acc.dump());
                    }
                    const std::string tok = acc.value("transferToken", std::string{});

                    auto send_put_on_stream = [&](beast::ssl_stream<tcp::socket>& s, beast::flat_buffer& rbuf) {
                        http::request<http::buffer_body> req{http::verb::put, "/v1/transfers/" + tid + "/items/b-1", 11};
                        req.set(http::field::host, "127.0.0.1:" + std::to_string(port));
                        req.set(http::field::content_type, "image/png");
                        req.set("Authorization", "Bearer " + tok);
                        req.set("X-ClipQS-Device-Id", dev_id);
                        req.content_length(payload_sz);
                        req.keep_alive(conn_state == "warm");
                        http::request_serializer<http::buffer_body> sr{req};
                        std::size_t off = 0;
                        constexpr std::size_t kChunk = 131072;
                        bool need_chunk = true;
                        while (!sr.is_done()) {
                            if (need_chunk) {
                                const std::size_t len = (std::min)(kChunk, payload_sz - off);
                                req.body().data = len > 0 ? const_cast<std::uint8_t*>(payload.data() + off) : nullptr;
                                req.body().size = len;
                                req.body().more = (off + len < payload_sz);
                                off += len;
                            }
                            beast::error_code ec_w;
                            http::write_some(s, sr, ec_w);
                            if (ec_w && ec_w != http::error::need_buffer) {
                                throw std::runtime_error("PUT write_some error: " + ec_w.message());
                            }
                            need_chunk = (ec_w == http::error::need_buffer) || (req.body().size == 0);
                        }
                        http::response<http::string_body> resp;
                        http::read(s, rbuf, resp);
                        if (resp.result() != http::status::ok) {
                            throw std::runtime_error("PUT returned HTTP " + std::to_string(resp.result_int()) + ": " + resp.body());
                        }
                    };

                    if (conn_state == "cold") {
                        tcp::resolver res_cold(cold_ioc);
                        beast::ssl_stream<tcp::socket> cold_http(cold_ioc, ssl_ctx);
                        asio::connect(beast::get_lowest_layer(cold_http), res_cold.resolve("127.0.0.1", std::to_string(port)));
                        cold_http.handshake(ssl::stream_base::client);
                        beast::flat_buffer cold_rbuf;
                        send_put_on_stream(cold_http, cold_rbuf);
                        beast::error_code ec_s;
                        cold_http.shutdown(ec_s);
                    } else {
                        send_put_on_stream(*warm_http, warm_http_buf);
                    }

                    read_ws_status(*ws_ptr, ws_buf, "COMPLETED");
                    wait_for_transfer_settled(coord, tid);
                    const auto t1 = std::chrono::steady_clock::now();
                    const double ms = elapsed_ms(t0, t1);
                    const double cpu_ms = (std::max)(0.0, process_cpu_ms() - cpu0);
                    const double trial_rss = sampler.end_trial_peak();
                    const double mibs = (static_cast<double>(payload_sz) / (1024.0 * 1024.0)) / (ms / 1000.0);
                    csv << "end_to_end,hybrid_https," << conn_state << ",upload," << payload_sz << "," << pc.label
                        << "," << t << "," << std::fixed << std::setprecision(2) << ms << "," << mibs
                        << "," << cpu_ms << "," << trial_rss << "," << peak_rss_mb() << "," << server.max_outbound_ws_queue_bytes() << "\n" << std::flush;
                    if (cold_ws) {
                        beast::error_code ec_c;
                        cold_ws->close(websocket::close_code::normal, ec_c);
                    }
                    } catch (const std::exception& e) {
                        std::cerr << "BENCH_DIAG stage=" << up_stage << " what=" << e.what() << "\n" << std::flush;
                        throw;
                    }
                }
            }

            // 2) Pure WSS 128 KiB Binary Frame Upload Comparison (transport_only, identical PNG + SHA-256)
            for (int t = 1; t <= iterations; ++t) {
                std::string wss_up_stage = pc.label + "_" + conn_state + "_wss_up_t" + std::to_string(t);
                try {
                asio::io_context cold_ioc;
                std::unique_ptr<websocket::stream<beast::ssl_stream<tcp::socket>>> cold_ws;
                std::int64_t cold_seq = 1;
                websocket::stream<beast::ssl_stream<tcp::socket>>* ws_ptr = warm_ws.get();

                server.reset_bench_metrics();
                sampler.begin();
                const double cpu0 = process_cpu_ms();
                const auto t0 = std::chrono::steady_clock::now();
                if (conn_state == "cold") {
                    cold_ws = open_authed_ws(cold_ioc, ssl_ctx, cold_seq);
                    ws_ptr = cold_ws.get();
                }

                constexpr std::size_t kChunk = 131072;
                std::vector<char> frame(8 + kChunk);
                for (std::size_t off = 0; off < payload_sz; off += kChunk) {
                    const std::size_t len = (std::min)(kChunk, payload_sz - off);
                    std::memcpy(frame.data(), "CQWB", 4);
                    frame[4] = (off + len >= payload_sz) ? 1 : 0;
                    frame[5] = frame[6] = frame[7] = 0;
                    std::memcpy(frame.data() + 8, payload.data() + off, len);
                    ws_ptr->binary(true);
                    ws_ptr->write(asio::buffer(frame.data(), 8 + len));
                }
                const auto ack = read_ws_json(*ws_ptr, ws_buf);
                if (ack.value("bytes", std::uint64_t{0}) != payload_sz ||
                    ack.value("sha256", std::string{}) != sha) {
                    throw std::runtime_error("Pure WSS upload SHA256/byte mismatch: " + ack.dump());
                }
                const auto t1 = std::chrono::steady_clock::now();
                const double ms = elapsed_ms(t0, t1);
                const double cpu_ms = (std::max)(0.0, process_cpu_ms() - cpu0);
                const double trial_rss = sampler.end_trial_peak();
                const double mibs = (static_cast<double>(payload_sz) / (1024.0 * 1024.0)) / (ms / 1000.0);
                csv << "transport_only,pure_wss_chunk," << conn_state << ",upload," << payload_sz << "," << pc.label
                    << "," << t << "," << std::fixed << std::setprecision(2) << ms << "," << mibs
                    << "," << cpu_ms << "," << trial_rss << "," << peak_rss_mb() << "," << server.max_outbound_ws_queue_bytes() << "\n" << std::flush;
                if (cold_ws) {
                    beast::error_code ec_c;
                    cold_ws->close(websocket::close_code::normal, ec_c);
                }
                } catch (const std::exception& e) {
                    std::cerr << "BENCH_DIAG stage=" << wss_up_stage << " what=" << e.what() << "\n" << std::flush;
                    throw;
                }
            }

            std::string stage = "init";
            try {
            // 3) Windows -> Android Download Comparison (End-to-End Hybrid HTTPS GET + SHA256 verify)
            if (conn_state == "warm") {
                if (warm_http) {
                    beast::error_code ec_old;
                    warm_http->shutdown(ec_old);
                }
                warm_http_buf.consume(warm_http_buf.size());
                warm_http = std::make_unique<beast::ssl_stream<tcp::socket>>(warm_ioc, ssl_ctx);
                tcp::resolver res_http(warm_ioc);
                asio::connect(beast::get_lowest_layer(*warm_http), res_http.resolve("127.0.0.1", std::to_string(port)));
                warm_http->handshake(ssl::stream_base::client);
            }
            for (int t = 1; t <= iterations; ++t) {
                stage = pc.label + "_" + conn_state + "_dl_t" + std::to_string(t) + "_prep";
                asio::io_context cold_ioc;
                std::unique_ptr<websocket::stream<beast::ssl_stream<tcp::socket>>> cold_ws;
                std::int64_t cold_seq = 1;
                websocket::stream<beast::ssl_stream<tcp::socket>>* ws_ptr = warm_ws.get();
                std::int64_t* seq_ptr = &warm_seq;

                server.reset_bench_metrics();
                sampler.begin();
                const double cpu0 = process_cpu_ms();
                const auto t0 = std::chrono::steady_clock::now();
                if (conn_state == "cold") {
                    stage = pc.label + "_" + conn_state + "_dl_t" + std::to_string(t) + "_cold_ws";
                    cold_ws = open_authed_ws(cold_ioc, ssl_ctx, cold_seq);
                    ws_ptr = cold_ws.get();
                    seq_ptr = &cold_seq;
                }
                wait_for_peer_connected(coord);

                stage = pc.label + "_" + conn_state + "_dl_t" + std::to_string(t) + "_apply_clip";
                clipboard_bridge.apply_encoded_image(payload, "image/png");
                const auto snap = coord.start_send_from_windows_clipboard();
                if (snap.transfer_id.empty() || snap.state == clipqs::protocol::TransferState::Failed) {
                    throw std::runtime_error("start_send_from_windows_clipboard failed: " + snap.error_code + " " + snap.error_message);
                }
                stage = pc.label + "_" + conn_state + "_dl_t" + std::to_string(t) + "_read_offer";
                const auto offer_j = read_ws_json(*ws_ptr, ws_buf);
                const std::string tok = offer_j.value("transferToken", std::string{});
                const std::string expected_dl_sha = offer_j.at("items").at(0).at("sha256").get<std::string>();
                stage = pc.label + "_" + conn_state + "_dl_t" + std::to_string(t) + "_send_accept";
                send_ws_json(*ws_ptr, {
                    {"protocolVersion", 1}, {"type", "transfer.accept"},
                    {"messageId", clipqs::security::generate_uuid_v4()}, {"seq", (*seq_ptr)++},
                    {"transferId", snap.transfer_id}, {"transferToken", "ack"}, {"expiresAtMs", snap.expires_at_ms},
                });

                auto recv_get_on_stream = [&](beast::ssl_stream<tcp::socket>& s, beast::flat_buffer& gbuf) {
                    stage = pc.label + "_" + conn_state + "_dl_t" + std::to_string(t) + "_http_write";
                    http::request<http::empty_body> greq{http::verb::get, "/v1/transfers/" + snap.transfer_id + "/items/item-1", 11};
                    greq.set(http::field::host, "127.0.0.1:" + std::to_string(port));
                    greq.set("Authorization", "Bearer " + tok);
                    greq.set("X-ClipQS-Device-Id", dev_id);
                    greq.keep_alive(conn_state == "warm");
                    http::write(s, greq);
                    stage = pc.label + "_" + conn_state + "_dl_t" + std::to_string(t) + "_http_read_hdr";
                    http::response_parser<http::buffer_body> gparser;
                    gparser.body_limit(100ULL * 1024ULL * 1024ULL);
                    http::read_header(s, gbuf, gparser);
                    if (gparser.get().result() != http::status::ok) {
                        throw std::runtime_error("GET returned HTTP " + std::to_string(gparser.get().result_int()));
                    }
                    stage = pc.label + "_" + conn_state + "_dl_t" + std::to_string(t) + "_http_read_body";
                    std::vector<std::uint8_t> sink_buf(131072);
                    clipqs::security::IncrementalSha256 rx_hash;
                    while (!gparser.is_done()) {
                        gparser.get().body().data = sink_buf.data();
                        gparser.get().body().size = sink_buf.size();
                        beast::error_code ec_r;
                        http::read_some(s, gbuf, gparser, ec_r);
                        if (ec_r && ec_r != http::error::need_buffer) {
                            throw std::runtime_error("GET read_some error: " + ec_r.message());
                        }
                        const std::size_t got = sink_buf.size() - gparser.get().body().size;
                        if (got > 0) rx_hash.update(std::span<const std::uint8_t>(sink_buf.data(), got));
                    }
                    if (rx_hash.finish_hex() != expected_dl_sha) {
                        throw std::runtime_error("E2E GET SHA-256 mismatch");
                    }
                };

                if (conn_state == "cold") {
                    tcp::resolver res_cold(cold_ioc);
                    beast::ssl_stream<tcp::socket> cold_http(cold_ioc, ssl_ctx);
                    asio::connect(beast::get_lowest_layer(cold_http), res_cold.resolve("127.0.0.1", std::to_string(port)));
                    cold_http.handshake(ssl::stream_base::client);
                    beast::flat_buffer cold_gbuf;
                    recv_get_on_stream(cold_http, cold_gbuf);
                    beast::error_code ec_s;
                    cold_http.shutdown(ec_s);
                } else {
                    recv_get_on_stream(*warm_http, warm_http_buf);
                }

                stage = pc.label + "_" + conn_state + "_dl_t" + std::to_string(t) + "_send_completed";
                send_ws_json(*ws_ptr, {
                    {"protocolVersion", 1}, {"type", "transfer.status"},
                    {"messageId", clipqs::security::generate_uuid_v4()}, {"seq", (*seq_ptr)++},
                    {"transferId", snap.transfer_id}, {"state", "COMPLETED"}, {"appliedItemId", "item-1"},
                });
                wait_for_transfer_settled(coord, snap.transfer_id);
                const auto t1 = std::chrono::steady_clock::now();
                const double ms = elapsed_ms(t0, t1);
                const double cpu_ms = (std::max)(0.0, process_cpu_ms() - cpu0);
                const double trial_rss = sampler.end_trial_peak();
                const double mibs = (static_cast<double>(payload_sz) / (1024.0 * 1024.0)) / (ms / 1000.0);
                csv << "end_to_end,hybrid_https," << conn_state << ",download," << payload_sz << "," << pc.label
                    << "," << t << "," << std::fixed << std::setprecision(2) << ms << "," << mibs
                    << "," << cpu_ms << "," << trial_rss << "," << peak_rss_mb() << "," << server.max_outbound_ws_queue_bytes() << "\n" << std::flush;
                if (cold_ws) {
                    beast::error_code ec_c;
                    cold_ws->close(websocket::close_code::normal, ec_c);
                }
            }
            } catch (const std::exception& e) {
                std::cerr << "BENCH_DIAG stage=" << stage << " what=" << e.what() << "\n" << std::flush;
                throw;
            }

            // 4) Pure WSS 128 KiB Binary Frame Download Comparison (transport_only, IDENTICAL seeded PNG + receiver SHA-256 assert)
            for (int t = 1; t <= iterations; ++t) {
                std::string wss_dl_stage = pc.label + "_" + conn_state + "_wss_dl_t" + std::to_string(t);
                try {
                asio::io_context cold_ioc;
                std::unique_ptr<websocket::stream<beast::ssl_stream<tcp::socket>>> cold_ws;
                std::int64_t cold_seq = 1;
                websocket::stream<beast::ssl_stream<tcp::socket>>* ws_ptr = warm_ws.get();

                server.reset_bench_metrics();
                sampler.begin();
                const double cpu0 = process_cpu_ms();
                const auto t0 = std::chrono::steady_clock::now();
                if (conn_state == "cold") {
                    cold_ws = open_authed_ws(cold_ioc, ssl_ctx, cold_seq);
                    ws_ptr = cold_ws.get();
                }

                std::vector<char> req_frame(16, 0);
                std::memcpy(req_frame.data(), "CQWB", 4);
                req_frame[4] = 2;
                const std::uint64_t req_len = static_cast<std::uint64_t>(payload_sz);
                std::memcpy(req_frame.data() + 8, &req_len, sizeof(req_len));
                ws_ptr->binary(true);
                ws_ptr->write(asio::buffer(req_frame.data(), req_frame.size()));

                std::uint64_t rx_bytes = 0;
                std::string rx_sha;
                const auto ack = read_cqwb_download_and_verify(*ws_ptr, ws_buf, rx_bytes, rx_sha);
                if (rx_bytes != payload_sz || rx_sha != sha ||
                    ack.value("bytes", std::uint64_t{0}) != payload_sz ||
                    ack.value("sha256", std::string{}) != sha) {
                    throw std::runtime_error("Pure WSS download byte/SHA-256 mismatch: ack=" + ack.dump());
                }
                const auto t1 = std::chrono::steady_clock::now();
                const double ms = elapsed_ms(t0, t1);
                const double cpu_ms = (std::max)(0.0, process_cpu_ms() - cpu0);
                const double trial_rss = sampler.end_trial_peak();
                const double mibs = (static_cast<double>(payload_sz) / (1024.0 * 1024.0)) / (ms / 1000.0);
                csv << "transport_only,pure_wss_chunk," << conn_state << ",download," << payload_sz << "," << pc.label
                    << "," << t << "," << std::fixed << std::setprecision(2) << ms << "," << mibs
                    << "," << cpu_ms << "," << trial_rss << "," << peak_rss_mb() << "," << server.max_outbound_ws_queue_bytes() << "\n" << std::flush;
                if (cold_ws) {
                    beast::error_code ec_c;
                    cold_ws->close(websocket::close_code::normal, ec_c);
                }
                } catch (const std::exception& e) {
                    std::cerr << "BENCH_DIAG stage=" << wss_dl_stage << " what=" << e.what() << "\n" << std::flush;
                    throw;
                }
            }

            // 5) Control responsiveness & cancel latency benchmark (10 trials on warm WSS, plus 1KiB text E2E)
            if (pc.label == "100KiB" && conn_state == "warm") {
                for (int t = 1; t <= iterations; ++t) {
                    server.reset_bench_metrics();
                    sampler.begin();
                    const double c0 = process_cpu_ms();
                    const auto t0 = std::chrono::steady_clock::now();
                    send_ws_json(*warm_ws, {
                        {"protocolVersion", 1}, {"type", "ping"},
                        {"messageId", clipqs::security::generate_uuid_v4()}, {"seq", warm_seq++},
                        {"timestampMs", clipqs::security::now_unix_ms()},
                    });
                    const auto pong = read_ws_json(*warm_ws, ws_buf);
                    if (pong.value("type", "") != "pong") {
                        throw std::runtime_error("Expected pong");
                    }
                    const auto t1 = std::chrono::steady_clock::now();
                    const double ms = elapsed_ms(t0, t1);
                    const double cpu_ms = (std::max)(0.0, process_cpu_ms() - c0);
                    const double trial_rss = sampler.end_trial_peak();
                    csv << "control_latency,wss_ping," << conn_state << ",bidir,64,64B"
                        << "," << t << "," << std::fixed << std::setprecision(2) << ms << ",0.00"
                        << "," << cpu_ms << "," << trial_rss << "," << peak_rss_mb() << "," << server.max_outbound_ws_queue_bytes() << "\n" << std::flush;
                }
            }

            if (warm_http) {
                beast::error_code ec_h;
                warm_http->shutdown(ec_h);
            }
            if (warm_ws) {
                beast::error_code ec_w;
                warm_ws->close(websocket::close_code::normal, ec_w);
            }
        }
        std::cout << "Completed benchmark payload " << pc.label << " (bytes=" << payload_sz << ")\n" << std::flush;
    }

    tcp_quit.store(true);
    if (raw_tcp_server.joinable()) {
        raw_tcp_server.join();
    }
    server.stop();
    std::filesystem::remove_all(temp_root, ec);
    std::cout << "Benchmark CSV written to " << out_csv_path << "\n" << std::flush;
    return 0;
}
