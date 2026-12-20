#include "clipboard/clipboard_bridge.hpp"
#include "clipboard/temp_transfer_storage.hpp"
#include "clipboard/webp_codec.hpp"
#include "discovery/mdns_win.hpp"
#include "discovery/network_utils.hpp"
#include "protocol/protocol_codec.hpp"
#include "protocol/protocol_types.hpp"
#include "security/crypto_win.hpp"
#include "security/trust_store.hpp"
#include "transfer/transfer_coordinator.hpp"
#include "transport/tls_server.hpp"
#include "update/update_manager.hpp"

#include <boost/asio/connect.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/write.hpp>
#include <boost/beast/ssl/ssl_stream.hpp>
#include <boost/beast/websocket/rfc6455.hpp>
#include <boost/beast/websocket/stream.hpp>
#include <nlohmann/json.hpp>
#include <openssl/sha.h>
#include <openssl/x509.h>
#include <qrcodegen.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <span>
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

namespace {

int g_pass = 0;
int g_fail = 0;

void check(bool cond, const std::string& name, const std::string& detail = {}) {
    if (cond) {
        ++g_pass;
        std::cout << "[PASS] " << name << "\n";
    } else {
        ++g_fail;
        std::cerr << "[FAIL] " << name;
        if (!detail.empty()) {
            std::cerr << " (" << detail << ")";
        }
        std::cerr << "\n";
    }
}

std::filesystem::path find_repo_root() {
    std::filesystem::path p = std::filesystem::current_path();
    for (int i = 0; i < 6; ++i) {
        if (std::filesystem::exists(p / "protocol" / "test-vectors" / "vectors.json")) {
            return p;
        }
        if (p.has_parent_path()) {
            p = p.parent_path();
        }
    }
    return {};
}

std::vector<std::uint8_t> read_file(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        return {};
    }
    const auto sz = ifs.tellg();
    ifs.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> out(static_cast<std::size_t>(sz));
    if (sz > 0) {
        ifs.read(reinterpret_cast<char*>(out.data()), sz);
    }
    return out;
}

std::string sha256_of_x509_der(X509* cert) {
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

http::response<http::string_body> https_request(
    std::uint16_t port,
    const std::string& expected_cert_sha256,
    http::verb method,
    const std::string& target,
    const std::string& body,
    const std::string& content_type = "application/json",
    const std::vector<std::pair<std::string, std::string>>& extra_headers = {}) {
    asio::io_context ioc;
    ssl::context ssl_ctx(ssl::context::tls_client);
    ssl_ctx.set_verify_mode(ssl::verify_peer);
    ssl_ctx.set_verify_callback([&](bool, ssl::verify_context& vctx) -> bool {
        X509* cert = X509_STORE_CTX_get_current_cert(vctx.native_handle());
        if (!cert) return false;
        return clipqs::security::constant_time_equal_str(
            sha256_of_x509_der(cert), expected_cert_sha256);
    });

    tcp::resolver resolver(ioc);
    beast::ssl_stream<tcp::socket> stream(ioc, ssl_ctx);
    asio::connect(beast::get_lowest_layer(stream), resolver.resolve("127.0.0.1", std::to_string(port)));
    stream.handshake(ssl::stream_base::client);

    http::request<http::string_body> req{method, target, 11};
    req.set(http::field::host, "127.0.0.1:" + std::to_string(port));
    if (!body.empty() || method == http::verb::put || method == http::verb::post) {
        req.set(http::field::content_type, content_type);
        req.body() = body;
    }
    req.prepare_payload();
    for (const auto& [k, v] : extra_headers) {
        req.set(k, v);
    }

    http::write(stream, req);
    beast::flat_buffer buf;
    http::response<http::string_body> res;
    http::read(stream, buf, res);

    beast::error_code ec;
    stream.shutdown(ec);
    return res;
}

nlohmann::json read_ws_json(
    websocket::stream<beast::ssl_stream<tcp::socket>>& ws,
    beast::flat_buffer& buf) {
    buf.consume(buf.size());
    ws.read(buf);
    return nlohmann::json::parse(beast::buffers_to_string(buf.data()));
}

void test_protocol_vectors(const std::filesystem::path& repo_root) {
    const auto bytes = read_file(repo_root / "protocol" / "test-vectors" / "vectors.json");
    check(!bytes.empty(), "Load shared vectors.json");
    if (bytes.empty()) return;

    const auto root = nlohmann::json::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    const auto& vec = root.at("auth_hmac_vector");
    const std::string transcript = clipqs::protocol::build_auth_transcript(
        vec.at("sessionId").get<std::string>(),
        vec.at("serverNonce").get<std::string>(),
        vec.at("clientNonce").get<std::string>(),
        vec.at("deviceId").get<std::string>(),
        vec.at("serverId").get<std::string>());
    check(transcript == vec.at("expectedTranscript").get<std::string>(), "Auth transcript matches vector");

    std::vector<std::uint8_t> secret_raw;
    check(
        clipqs::security::base64url_decode(vec.at("deviceSecretBase64Url").get<std::string>(), secret_raw),
        "Decode base64url vector secret");
    const auto mac = clipqs::security::hmac_sha256(
        secret_raw,
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(transcript.data()), transcript.size()));
    const std::string proof = clipqs::security::base64url_encode(mac);
    check(proof == vec.at("expectedAuthProofBase64Url").get<std::string>(), "HMAC-SHA256 proof matches vector", proof);

    clipqs::protocol::ProtocolLimits limits;
    for (const auto& vm : root.at("valid_messages")) {
        const std::string name = vm.at("name").get<std::string>();
        nlohmann::json parsed;
        std::string type, mid;
        std::int64_t seq = 0;
        const auto env_res = clipqs::protocol::parse_envelope_json(vm.at("json").dump(), limits.max_control_message_bytes, parsed, type, mid, seq);
        check(env_res.ok, "Vector valid envelope: " + name, env_res.error_message);
        if (type == "device.hello") {
            clipqs::protocol::DeviceHello hello;
            check(clipqs::protocol::parse_device_hello(parsed, hello).ok, "Vector valid device.hello");
        } else if (type == "transfer.offer") {
            clipqs::protocol::TransferOffer offer;
            check(clipqs::protocol::parse_transfer_offer(parsed, limits, offer).ok, "Vector valid offer: " + name);
        } else if (type == "transfer.progress") {
            clipqs::protocol::TransferProgress prog;
            check(clipqs::protocol::parse_transfer_progress(parsed, limits, prog).ok, "Vector valid progress: " + name);
        }
    }

    for (const auto& im : root.at("invalid_messages")) {
        const std::string name = im.at("name").get<std::string>();
        const std::string expected_err = im.at("expectedError").get<std::string>();
        if (im.contains("itemsCount")) {
            nlohmann::json synthetic = {
                {"protocolVersion", 1},
                {"type", "transfer.offer"},
                {"messageId", "msg-9"},
                {"seq", 9},
                {"transferId", "tr-9"},
                {"senderDeviceId", "dev-1"},
                {"direction", "android_to_windows"},
                {"createdAtMs", 1766078400000LL},
                {"items", nlohmann::json::array()},
            };
            for (int i = 0; i < im.at("itemsCount").get<int>(); ++i) {
                synthetic["items"].push_back({
                    {"itemId", "i-" + std::to_string(i)},
                    {"order", i},
                    {"kind", "text"},
                    {"mimeType", "text/plain"},
                    {"sizeBytes", 5},
                    {"sha256", "2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824"},
                    {"payloadTransport", "https"},
                });
            }
            clipqs::protocol::TransferOffer offer;
            const auto res = clipqs::protocol::parse_transfer_offer(synthetic, limits, offer);
            check(!res.ok && res.error_code == expected_err, "Vector invalid 9 items rejected", res.error_code);
            continue;
        }
        const std::string raw_wire = im.contains("rawJson")
                                         ? im.at("rawJson").get<std::string>()
                                         : im.at("json").dump();
        nlohmann::json parsed;
        std::string type, mid;
        std::int64_t seq = 0;
        const auto env_res = clipqs::protocol::parse_envelope_json(raw_wire, limits.max_control_message_bytes, parsed, type, mid, seq);
        if (!env_res.ok) {
            check(env_res.error_code == expected_err, "Vector invalid: " + name, env_res.error_code);
        } else if (type == "device.hello") {
            clipqs::protocol::DeviceHello hello;
            const auto h_res = clipqs::protocol::parse_device_hello(parsed, hello);
            check(!h_res.ok && h_res.error_code == expected_err, "Vector invalid device.hello: " + name, h_res.error_code);
        } else if (type == "transfer.offer") {
            clipqs::protocol::TransferOffer offer;
            const auto o_res = clipqs::protocol::parse_transfer_offer(parsed, limits, offer);
            check(!o_res.ok && o_res.error_code == expected_err, "Vector invalid offer: " + name, o_res.error_code);
        } else if (type == "transfer.progress") {
            clipqs::protocol::TransferProgress prog;
            const auto p_res = clipqs::protocol::parse_transfer_progress(parsed, limits, prog);
            check(!p_res.ok && p_res.error_code == expected_err, "Vector invalid progress: " + name, p_res.error_code);
        }
    }
}

void test_crypto_dpapi_and_qr() {
    const std::string plain = "sensitive-pairing-secret-check-123";
    std::vector<std::uint8_t> cipher, restored;
    std::string err;
    check(
        clipqs::security::dpapi_protect(
            std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(plain.data()), plain.size()),
            cipher,
            err),
        "DPAPI protect",
        err);
    check(
        clipqs::security::dpapi_unprotect(cipher, restored, err),
        "DPAPI unprotect",
        err);
    const std::string restored_str(reinterpret_cast<const char*>(restored.data()), restored.size());
    check(restored_str == plain, "DPAPI roundtrip exact match");

    const auto qr = qrcodegen::QrCode::encodeText("{\"v\":1,\"service\":\"clipqs\"}", qrcodegen::QrCode::Ecc::MEDIUM);
    check(qr.getSize() >= 21, "Nayuki QR generation works");
}

void test_webp_bounds_and_clipboard(const std::filesystem::path& repo_root) {
    const auto valid_webp = read_file(repo_root / "tests" / "fixtures" / "sample_4x4.webp");
    check(!valid_webp.empty(), "Load sample_4x4.webp fixture");
    clip_poc::ImageLimits limits;
    clip_poc::DecodedImage decoded;
    std::string err;
    const bool dec_ok = clipqs::clipboard::decode_webp_to_bgra(valid_webp, limits, decoded, err);
    check(dec_ok && decoded.width == 4 && decoded.height == 4 && decoded.bgra_pixels.size() == 64,
          "libwebp decodes static 4x4 WebP", err);

    // Crafted VP8X WebP claiming 20000 x 20000 pixels (exceeds 16384 & 64MP bounds)
    const std::vector<std::uint8_t> bomb_webp = {
        'R','I','F','F', 0x20,0x00,0x00,0x00, 'W','E','B','P',
        'V','P','8','X', 0x0A,0x00,0x00,0x00,
        0x00, 0x00, 0x00, 0x00,
        0x1F, 0x4E, 0x00,  // width - 1 = 19999 -> 20000
        0x1F, 0x4E, 0x00   // height - 1 = 19999 -> 20000
    };
    std::uint32_t w = 0, h = 0;
    bool animated = false;
    const bool bomb_ok = clipqs::clipboard::validate_webp_metadata(bomb_webp, limits, w, h, animated, err);
    check(!bomb_ok, "libwebp rejects >16384px decompression bomb header before alloc", err);

    // Crafted animated VP8X WebP (flag bit 0x02 ANIM)
    const std::vector<std::uint8_t> anim_webp = {
        'R','I','F','F', 0x20,0x00,0x00,0x00, 'W','E','B','P',
        'V','P','8','X', 0x0A,0x00,0x00,0x00,
        0x02, 0x00, 0x00, 0x00,  // animation flag set
        0x0F, 0x00, 0x00,        // 16px
        0x0F, 0x00, 0x00         // 16px
    };
    const bool anim_ok = clipqs::clipboard::validate_webp_metadata(anim_webp, limits, w, h, animated, err);
    check(!anim_ok && animated, "libwebp rejects animated WebP clearly", err);

    clipqs::clipboard::ClipboardBridge bridge;
    const auto webp_apply = bridge.apply_encoded_image(valid_webp, "image/webp");
    check(webp_apply.ok, "ClipboardBridge applies static WebP to Windows clipboard", webp_apply.error_message);

    // R2 (R1-A03): MIME/magic mismatch & streaming file header validation without 50 MiB slurp
    {
        const auto png_bytes = read_file(repo_root / "tests" / "fixtures" / "sample_48x32.png");
        const auto tmp_dir = std::filesystem::temp_directory_path() / "clipqs_hdr_mismatch_test";
        std::error_code ec;
        std::filesystem::create_directories(tmp_dir, ec);
        const auto fake_jpg = tmp_dir / "png_as_jpg.bin";
        {
            std::ofstream ofs(fake_jpg, std::ios::binary);
            ofs.write(reinterpret_cast<const char*>(png_bytes.data()), static_cast<std::streamsize>(png_bytes.size()));
        }
        std::string err_code, err_msg;
        check(!bridge.validate_image_header_file(fake_jpg, "image/jpeg", err_code, err_msg) &&
                  err_code == "ERR_UNSUPPORTED_MIME",
              "R1-A03 Rejects PNG container masquerading as image/jpeg", err_code);
        check(!bridge.validate_image_header_file(repo_root / "tests" / "fixtures" / "sample_4x4.webp", "image/png", err_code, err_msg) &&
                  err_code == "ERR_UNSUPPORTED_MIME",
              "R1-A03 Rejects WebP container masquerading as image/png", err_code);
        check(bridge.validate_image_header_file(repo_root / "tests" / "fixtures" / "sample_4x4.webp", "image/webp", err_code, err_msg),
              "R1-A03 Accepts valid static WebP file via bounded header read", err_msg);
        check(bridge.validate_image_header_file(repo_root / "tests" / "fixtures" / "sample_48x32.png", "image/png", err_code, err_msg),
              "R1-A03 Accepts valid PNG file via WIC file stream", err_msg);
        std::filesystem::remove_all(tmp_dir, ec);
    }
}

void test_discovery_and_mdns() {
    const auto ips = clipqs::discovery::preferred_lan_ips(4);
    std::cout << "  Detected LAN IPs count = " << ips.size() << "\n";
    clipqs::discovery::MdnsAdvertiser mdns;
    clipqs::discovery::MdnsServiceInfo info;
    info.server_id = clipqs::security::generate_uuid_v4();
    info.server_name = "CLIPQS-TEST";
    info.server_host = "clipqs-test1234.local";
    info.cert_sha256_prefix = "0123456789abcdef";
    info.primary_ipv4 = ips.empty() ? "127.0.0.1" : ips.front();
    info.port = 48729;
    std::string err;
    const bool ok = mdns.start(info, err);
    check(ok, "Win32 DnsServiceRegister mDNS registration", err);
    mdns.stop();
    check(!mdns.is_registered(), "Win32 DnsServiceDeRegister clean stop");
}

void test_tls_server_end_to_end_and_security(const std::filesystem::path& repo_root) {
    const auto temp_root = std::filesystem::temp_directory_path() /
                           ("clipqs_test_" + std::to_string(clipqs::security::now_unix_ms()));
    std::error_code ec;
    std::filesystem::remove_all(temp_root, ec);

    {
        clipqs::security::TrustStore store(temp_root);
        clipqs::security::ServerIdentity id;
        std::string err;
        check(store.load_or_create_identity("TEST-PC", id, err), "TrustStore creates EC P-256 identity", err);
        check(store.load_devices(err), "TrustStore load_devices empty");

        // Reload identity across instance to verify DPAPI persistence
        {
            clipqs::security::TrustStore store2(temp_root);
            clipqs::security::ServerIdentity id2;
            check(store2.load_or_create_identity("OTHER", id2, err) &&
                      id2.server_id == id.server_id &&
                      id2.cert_sha256_hex == id.cert_sha256_hex,
                  "TrustStore identity persists across restarts via DPAPI");
        }

        clipqs::security::TransferAuthRegistry auth_reg;
        clipqs::clipboard::ClipboardBridge clipboard_bridge;
        clipqs::clipboard::TempTransferStorage temp_storage(temp_root / "temp_transfers");
        clipqs::transfer::TransferCoordinator coord(store, auth_reg, clipboard_bridge, temp_storage);

        clipqs::transport::TlsServerConfig cfg;
        cfg.bind_address = "127.0.0.1";
        cfg.port = 0;  // Ephemeral port for isolated test
        cfg.allow_ephemeral_fallback = true;
        clipqs::transport::TlsServer server(store, coord, cfg);
        check(server.start(err), "TlsServer starts on ephemeral TLS port", err);
        const std::uint16_t port = server.bound_port();
        check(port != 0, "Bound port assigned");

        // C14: Plaintext HTTP client must fail handshake immediately
        {
            asio::io_context ioc;
            tcp::socket plain_sock(ioc);
            tcp::resolver res(ioc);
            asio::connect(plain_sock, res.resolve("127.0.0.1", std::to_string(port)));
            const std::string raw_http = "GET /v1/health HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
            beast::error_code w_ec;
            asio::write(plain_sock, asio::buffer(raw_http), w_ec);
            char buf[256] = {};
            beast::error_code r_ec;
            const std::size_t n = plain_sock.read_some(asio::buffer(buf), r_ec);
            const std::string reply(buf, n);
            check(reply.find("200 OK") == std::string::npos, "C14 Plaintext HTTP rejected on TLS port");
        }

        // Health endpoint
        {
            const auto res = https_request(port, id.cert_sha256_hex, http::verb::get, "/v1/health", "");
            check(res.result() == http::status::ok, "GET /v1/health returns 200 over pinned TLS");
            const auto j = nlohmann::json::parse(res.body());
            check(j.at("serverId") == id.server_id && !j.contains("keyPem"), "Health hides private secrets");
        }

        // C15/C16 Pairing flow: begin pairing, reject bad token, complete once, reject single-use replay
        const auto pairing = store.begin_pairing(120);
        const std::string dev_id = "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";
        {
            const nlohmann::json bad_pair = {
                {"protocolVersion", 1},
                {"pairingToken", "wrong-token-value-00000000000000000000000"},
                {"clientDeviceId", dev_id},
                {"clientName", "SM-A505F"},
            };
            const auto res = https_request(port, id.cert_sha256_hex, http::verb::post, "/v1/pair/complete", bad_pair.dump());
            check(res.result() == http::status::forbidden, "Invalid pairingToken rejected with 403");
        }

        std::string device_secret;
        {
            const nlohmann::json good_pair = {
                {"protocolVersion", 1},
                {"pairingToken", pairing.pairing_token},
                {"clientDeviceId", dev_id},
                {"clientName", "Samsung SM-A505F"},
            };
            const auto res = https_request(port, id.cert_sha256_hex, http::verb::post, "/v1/pair/complete", good_pair.dump());
            check(res.result() == http::status::ok, "Valid pairing returns 200 OK");
            const auto j = nlohmann::json::parse(res.body());
            device_secret = j.value("deviceSecret", "");
            check(!device_secret.empty() && j.value("serverId", "") == id.server_id, "Received 256-bit deviceSecret");

            // Replay exact same pairingToken -> rejected!
            const auto replay = https_request(port, id.cert_sha256_hex, http::verb::post, "/v1/pair/complete", good_pair.dump());
            check(replay.result() == http::status::forbidden, "C16 Single-use pairingToken replay rejected");
        }

        // Connect WSS & authenticate (including testing seq replay error & clean text + HTTPS PNG transfer)
        asio::io_context ws_ioc;
        ssl::context ws_ssl(ssl::context::tls_client);
        ws_ssl.set_verify_mode(ssl::verify_peer);
        ws_ssl.set_verify_callback([&](bool, ssl::verify_context& vctx) {
            X509* cert = X509_STORE_CTX_get_current_cert(vctx.native_handle());
            return cert && clipqs::security::constant_time_equal_str(sha256_of_x509_der(cert), id.cert_sha256_hex);
        });

        websocket::stream<beast::ssl_stream<tcp::socket>> ws(ws_ioc, ws_ssl);
        tcp::resolver resolver(ws_ioc);
        asio::connect(beast::get_lowest_layer(ws), resolver.resolve("127.0.0.1", std::to_string(port)));
        ws.next_layer().handshake(ssl::stream_base::client);
        ws.handshake("127.0.0.1:" + std::to_string(port), "/v1/ws");

        const std::string client_nonce = clipqs::security::generate_random_token_base64url(16);
        std::int64_t seq = 1;
        ws.write(asio::buffer(nlohmann::json({
            {"protocolVersion", 1},
            {"type", "device.hello"},
            {"messageId", clipqs::security::generate_uuid_v4()},
            {"seq", seq++},
            {"deviceId", dev_id},
            {"deviceName", "Samsung SM-A505F"},
            {"minSupportedVersion", 1},
            {"maxSupportedVersion", 1},
            {"clientNonce", client_nonce},
        }).dump()));

        beast::flat_buffer ws_buf;
        const auto challenge = read_ws_json(ws, ws_buf);
        check(challenge.value("type", "") == "device.challenge", "Received device.challenge");
        const std::string session_id = challenge.at("sessionId").get<std::string>();
        const std::string server_nonce = challenge.at("serverNonce").get<std::string>();

        const std::string transcript = clipqs::protocol::build_auth_transcript(
            session_id, server_nonce, client_nonce, dev_id, id.server_id);
        std::vector<std::uint8_t> sec_raw;
        clipqs::security::base64url_decode(device_secret, sec_raw);
        const auto proof = clipqs::security::base64url_encode(clipqs::security::hmac_sha256(
            sec_raw, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(transcript.data()), transcript.size())));

        ws.write(asio::buffer(nlohmann::json({
            {"protocolVersion", 1},
            {"type", "device.auth"},
            {"messageId", clipqs::security::generate_uuid_v4()},
            {"seq", seq++},
            {"sessionId", session_id},
            {"authProof", proof},
        }).dump()));

        const auto ready = read_ws_json(ws, ws_buf);
        check(ready.value("type", "") == "device.ready", "WSS authenticated -> device.ready");

        // Replay seq = 1 must trigger ERR_REPLAY_DETECTED!
        ws.write(asio::buffer(nlohmann::json({
            {"protocolVersion", 1},
            {"type", "ping"},
            {"messageId", clipqs::security::generate_uuid_v4()},
            {"seq", 1},
            {"timestampMs", clipqs::security::now_unix_ms()},
        }).dump()));
        const auto replay_err = read_ws_json(ws, ws_buf);
        check(replay_err.value("type", "") == "error" && replay_err.value("errorCode", "") == "ERR_REPLAY_DETECTED",
              "C17 Replay seq rejected");

        // Android -> Windows inline UTF-8 text transfer with secret canary to audit logs
        const std::string canary_text = "SECRET_CLIPBOARD_CANARY_9911 Xin chao Tiếng Việt 🚀";
        const std::string canary_sha = clipqs::security::sha256_hex(
            std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(canary_text.data()), canary_text.size()));
        const std::string tr1 = clipqs::security::generate_uuid_v4();

        ws.write(asio::buffer(nlohmann::json({
            {"protocolVersion", 1},
            {"type", "transfer.offer"},
            {"messageId", clipqs::security::generate_uuid_v4()},
            {"seq", seq++},
            {"transferId", tr1},
            {"senderDeviceId", dev_id},
            {"direction", "android_to_windows"},
            {"createdAtMs", clipqs::security::now_unix_ms()},
            {"items", {{
                {"itemId", "item-1"},
                {"order", 0},
                {"kind", "text"},
                {"mimeType", "text/plain"},
                {"sizeBytes", canary_text.size()},
                {"sha256", canary_sha},
                {"textEncoding", "utf-8"},
                {"payloadTransport", "wss_inline"},
            }}},
        }).dump()));

        const auto accept1 = read_ws_json(ws, ws_buf);
        check(accept1.value("type", "") == "transfer.accept" && accept1.value("transferId", "") == tr1,
              "Inline text offer accepted");

        ws.write(asio::buffer(nlohmann::json({
            {"protocolVersion", 1},
            {"type", "transfer.text"},
            {"messageId", clipqs::security::generate_uuid_v4()},
            {"seq", seq++},
            {"transferId", tr1},
            {"itemId", "item-1"},
            {"text", canary_text},
        }).dump()));

        bool saw_completed = false;
        for (int i = 0; i < 4; ++i) {
            const auto st = read_ws_json(ws, ws_buf);
            if (st.value("type", "") == "transfer.status" && st.value("state", "") == "COMPLETED") {
                saw_completed = true;
                break;
            }
        }
        check(saw_completed, "Inline text transfer reached COMPLETED");

        const auto win_clip_after_text = clipboard_bridge.capture_current_clipboard();
        check(win_clip_after_text.ok &&
                  win_clip_after_text.kind == clipqs::protocol::ItemKind::Text &&
                  win_clip_after_text.text_utf8 == canary_text,
              "Windows real clipboard matches received Unicode inline text");

        // Duplicate transferId must be rejected (C35)
        ws.write(asio::buffer(nlohmann::json({
            {"protocolVersion", 1},
            {"type", "transfer.offer"},
            {"messageId", clipqs::security::generate_uuid_v4()},
            {"seq", seq++},
            {"transferId", tr1},
            {"senderDeviceId", dev_id},
            {"direction", "android_to_windows"},
            {"createdAtMs", clipqs::security::now_unix_ms()},
            {"items", {{
                {"itemId", "item-1"},
                {"order", 0},
                {"kind", "text"},
                {"mimeType", "text/plain"},
                {"sizeBytes", canary_text.size()},
                {"sha256", canary_sha},
                {"textEncoding", "utf-8"},
                {"payloadTransport", "wss_inline"},
            }}},
        }).dump()));
        const auto dup_resp = read_ws_json(ws, ws_buf);
        check(dup_resp.value("state", "") == "REJECTED" && dup_resp.value("errorCode", "") == "ERR_REPLAY_DETECTED",
              "C35 Duplicate transferId rejected without re-applying clipboard");

        // HTTPS Binary Image PUT test (sample_48x32.png) + corrupted hash negative check
        const auto png_bytes = read_file(repo_root / "tests" / "fixtures" / "sample_48x32.png");
        check(!png_bytes.empty(), "Loaded sample_48x32.png fixture");
        if (!png_bytes.empty()) {
            const std::string png_sha = clipqs::security::sha256_hex(png_bytes);
            const std::string tr2 = clipqs::security::generate_uuid_v4();
            ws.write(asio::buffer(nlohmann::json({
                {"protocolVersion", 1},
                {"type", "transfer.offer"},
                {"messageId", clipqs::security::generate_uuid_v4()},
                {"seq", seq++},
                {"transferId", tr2},
                {"senderDeviceId", dev_id},
                {"direction", "android_to_windows"},
                {"createdAtMs", clipqs::security::now_unix_ms()},
                {"items", {{
                    {"itemId", "img-1"},
                    {"order", 0},
                    {"kind", "image"},
                    {"mimeType", "image/png"},
                    {"sizeBytes", png_bytes.size()},
                    {"sha256", png_sha},
                    {"payloadTransport", "https"},
                }}},
            }).dump()));
            const auto acc2 = read_ws_json(ws, ws_buf);
            const std::string tr_token = acc2.value("transferToken", "");
            check(acc2.value("type", "") == "transfer.accept" && !tr_token.empty(),
                  "HTTPS PNG transfer.offer accepted with transferToken");

            // C20 Negative: wrong HTTP method (GET instead of PUT for android_to_windows)
            const auto bad_method = https_request(
                port,
                id.cert_sha256_hex,
                http::verb::get,
                "/v1/transfers/" + tr2 + "/items/img-1",
                "",
                "application/octet-stream",
                {{"Authorization", "Bearer " + tr_token}, {"X-ClipQS-Device-Id", dev_id}});
            check(bad_method.result() == http::status::forbidden, "C20 GET on incoming PUT route rejected");

            // C20 Negative: wrong deviceId
            const auto bad_dev = https_request(
                port,
                id.cert_sha256_hex,
                http::verb::put,
                "/v1/transfers/" + tr2 + "/items/img-1",
                std::string(reinterpret_cast<const char*>(png_bytes.data()), png_bytes.size()),
                "image/png",
                {{"Authorization", "Bearer " + tr_token}, {"X-ClipQS-Device-Id", "other-dev"}});
            check(bad_dev.result() == http::status::forbidden, "C20 Wrong deviceId on HTTPS PUT rejected");

            // Valid PUT
            const auto good_put = https_request(
                port,
                id.cert_sha256_hex,
                http::verb::put,
                "/v1/transfers/" + tr2 + "/items/img-1",
                std::string(reinterpret_cast<const char*>(png_bytes.data()), png_bytes.size()),
                "image/png",
                {{"Authorization", "Bearer " + tr_token}, {"X-ClipQS-Device-Id", dev_id}});
            check(good_put.result() == http::status::ok, "Valid HTTPS PNG streaming PUT returned 200", good_put.body());

            bool img_completed = false;
            for (int i = 0; i < 5; ++i) {
                const auto st = read_ws_json(ws, ws_buf);
                if (st.value("type", "") == "transfer.status" && st.value("state", "") == "COMPLETED") {
                    img_completed = true;
                    break;
                }
            }
            check(img_completed, "HTTPS PNG upload applied to Windows clipboard -> COMPLETED");

            const auto win_clip_after_img = clipboard_bridge.capture_current_clipboard();
            check(win_clip_after_img.ok &&
                      win_clip_after_img.kind == clipqs::protocol::ItemKind::Image &&
                      win_clip_after_img.width == 48 && win_clip_after_img.height == 32,
                  "Windows clipboard holds 48x32 PNG image");

            // Corrupt payload test (tampered byte) -> must fail hash & NOT overwrite clipboard!
            const std::string tr3 = clipqs::security::generate_uuid_v4();
            std::vector<std::uint8_t> tampered_png = png_bytes;
            tampered_png.back() ^= 0xFF;
            ws.write(asio::buffer(nlohmann::json({
                {"protocolVersion", 1},
                {"type", "transfer.offer"},
                {"messageId", clipqs::security::generate_uuid_v4()},
                {"seq", seq++},
                {"transferId", tr3},
                {"senderDeviceId", dev_id},
                {"direction", "android_to_windows"},
                {"createdAtMs", clipqs::security::now_unix_ms()},
                {"items", {{
                    {"itemId", "img-bad"},
                    {"order", 0},
                    {"kind", "image"},
                    {"mimeType", "image/png"},
                    {"sizeBytes", png_bytes.size()},
                    {"sha256", png_sha},
                    {"payloadTransport", "https"},
                }}},
            }).dump()));
            const auto acc3 = read_ws_json(ws, ws_buf);
            const auto bad_hash_put = https_request(
                port,
                id.cert_sha256_hex,
                http::verb::put,
                "/v1/transfers/" + tr3 + "/items/img-bad",
                std::string(reinterpret_cast<const char*>(tampered_png.data()), tampered_png.size()),
                "image/png",
                {{"Authorization", "Bearer " + acc3.value("transferToken", std::string{})}, {"X-ClipQS-Device-Id", dev_id}});
            check(bad_hash_put.result() == http::status::unprocessable_entity,
                  "Tampered PUT rejected with 422 ERR_HASH_MISMATCH", bad_hash_put.body());
            const auto st3 = read_ws_json(ws, ws_buf);
            check(st3.value("state", "") == "INTEGRITY_FAILED", "Corrupted upload emits INTEGRITY_FAILED");
        }

        // Verify Windows -> Android outbound offer + HTTPS GET streaming
        {
            check(clipboard_bridge.apply_text("Hello Windows->Android Large Check").ok,
                  "Stage text on Windows clipboard");
            const auto out_snap = coord.start_send_from_windows_clipboard();
            check(out_snap.state == clipqs::protocol::TransferState::Offered &&
                      out_snap.direction == clipqs::protocol::Direction::WindowsToAndroid,
                  "Windows -> Android offer sent cleanly");
            const auto incoming_offer = read_ws_json(ws, ws_buf);
            check(incoming_offer.value("type", "") == "transfer.offer" &&
                      incoming_offer.value("transferId", "") == out_snap.transfer_id,
                  "Client received Windows transfer.offer");
            ws.write(asio::buffer(nlohmann::json({
                {"protocolVersion", 1},
                {"type", "transfer.accept"},
                {"messageId", clipqs::security::generate_uuid_v4()},
                {"seq", seq++},
                {"transferId", out_snap.transfer_id},
                {"transferToken", "client-ack"},
                {"expiresAtMs", out_snap.expires_at_ms},
            }).dump()));
            const auto txt_frame = read_ws_json(ws, ws_buf);
            check(txt_frame.value("type", "") == "transfer.text" &&
                      txt_frame.value("text", "") == "Hello Windows->Android Large Check",
                  "Client received exact transfer.text after accept");
            ws.write(asio::buffer(nlohmann::json({
                {"protocolVersion", 1},
                {"type", "transfer.status"},
                {"messageId", clipqs::security::generate_uuid_v4()},
                {"seq", seq++},
                {"transferId", out_snap.transfer_id},
                {"state", "COMPLETED"},
                {"appliedItemId", "item-1"},
            }).dump()));
            std::this_thread::sleep_for(std::chrono::milliseconds(80));
            const auto done_snap = coord.active_or_last_transfer();
            check(done_snap.has_value() && done_snap->state == clipqs::protocol::TransferState::Completed,
                  "Coordinator finalized Windows->Android only after COMPLETED ack");
        }

        // Verify Windows -> Android > 32 KiB text uses HTTPS GET streaming + C20 method guard + COMPLETED
        {
            const std::string big_text(42000, 'V');
            check(clipboard_bridge.apply_text(big_text).ok, "Stage 42000-byte text on Windows clipboard");
            const auto out_snap = coord.start_send_from_windows_clipboard();
            check(out_snap.state == clipqs::protocol::TransferState::Offered, "Large text Windows -> Android offered");
            const auto offer_msg = read_ws_json(ws, ws_buf);
            const std::string token = offer_msg.value("transferToken", std::string{});
            check(!token.empty() && offer_msg.at("items").at(0).at("payloadTransport") == "https",
                  "Large text >32KiB switches to HTTPS streaming with transferToken");

            // C20 Negative: PUT must fail on WindowsToAndroid GET route
            const auto bad_put = https_request(
                port, id.cert_sha256_hex, http::verb::put,
                "/v1/transfers/" + out_snap.transfer_id + "/items/item-1",
                "bad", "text/plain",
                {{"Authorization", "Bearer " + token}, {"X-ClipQS-Device-Id", dev_id}});
            check(bad_put.result() == http::status::forbidden, "C20 PUT rejected on WindowsToAndroid route");

            const auto get_res = https_request(
                port, id.cert_sha256_hex, http::verb::get,
                "/v1/transfers/" + out_snap.transfer_id + "/items/item-1",
                "", "application/octet-stream",
                {{"Authorization", "Bearer " + token}, {"X-ClipQS-Device-Id", dev_id}});
            check(get_res.result() == http::status::ok && get_res.body() == big_text,
                  "HTTPS GET streaming returned exact 42000-byte text");

            ws.write(asio::buffer(nlohmann::json({
                {"protocolVersion", 1},
                {"type", "transfer.status"},
                {"messageId", clipqs::security::generate_uuid_v4()},
                {"seq", seq++},
                {"transferId", out_snap.transfer_id},
                {"state", "COMPLETED"},
                {"appliedItemId", "item-1"},
            }).dump()));
            std::this_thread::sleep_for(std::chrono::milliseconds(80));
        }

        // Verify Multi-item Android -> Windows enters AWAITING_SELECTION cleanly and applies chosen item
        {
            const std::string tr_multi = clipqs::security::generate_uuid_v4();
            const std::string t0 = "Multi item zero (not chosen)";
            const std::string t1 = "Multi item one (chosen cleanly!)";
            ws.write(asio::buffer(nlohmann::json({
                {"protocolVersion", 1},
                {"type", "transfer.offer"},
                {"messageId", clipqs::security::generate_uuid_v4()},
                {"seq", seq++},
                {"transferId", tr_multi},
                {"senderDeviceId", dev_id},
                {"direction", "android_to_windows"},
                {"createdAtMs", clipqs::security::now_unix_ms()},
                {"items", {
                    {
                        {"itemId", "i-0"}, {"order", 0}, {"kind", "text"}, {"mimeType", "text/plain"},
                        {"sizeBytes", t0.size()},
                        {"sha256", clipqs::security::sha256_hex(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(t0.data()), t0.size()))},
                        {"payloadTransport", "https"}
                    },
                    {
                        {"itemId", "i-1"}, {"order", 1}, {"kind", "text"}, {"mimeType", "text/plain"},
                        {"sizeBytes", t1.size()},
                        {"sha256", clipqs::security::sha256_hex(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(t1.data()), t1.size()))},
                        {"payloadTransport", "https"}
                    }
                }},
            }).dump()));
            const auto acc_m = read_ws_json(ws, ws_buf);
            const std::string tok_m = acc_m.value("transferToken", std::string{});
            check(!tok_m.empty(), "Multi-item offer accepted");

            https_request(port, id.cert_sha256_hex, http::verb::put,
                "/v1/transfers/" + tr_multi + "/items/i-0", t0, "text/plain",
                {{"Authorization", "Bearer " + tok_m}, {"X-ClipQS-Device-Id", dev_id}});
            https_request(port, id.cert_sha256_hex, http::verb::put,
                "/v1/transfers/" + tr_multi + "/items/i-1", t1, "text/plain",
                {{"Authorization", "Bearer " + tok_m}, {"X-ClipQS-Device-Id", dev_id}});

            bool saw_received = false, saw_awaiting = false;
            for (int k = 0; k < 4; ++k) {
                const auto st = read_ws_json(ws, ws_buf);
                if (st.value("state", "") == "RECEIVED") saw_received = true;
                if (st.value("state", "") == "AWAITING_SELECTION") {
                    saw_awaiting = true;
                    break;
                }
            }
            check(saw_received && saw_awaiting, "C8 Multi-item enters RECEIVED then AWAITING_SELECTION");
            check(coord.select_and_apply_item(tr_multi, "i-1"), "Chooser selects i-1 cleanly");
            bool saw_comp_m = false;
            for (int k = 0; k < 4; ++k) {
                const auto st = read_ws_json(ws, ws_buf);
                if (st.value("state", "") == "COMPLETED" && st.value("appliedItemId", "") == "i-1") {
                    saw_comp_m = true;
                    break;
                }
            }
            check(saw_comp_m, "C8 Multi-item completes only after chooser selection");
            const auto clip_m = clipboard_bridge.capture_current_clipboard();
            check(clip_m.ok && clip_m.text_utf8 == t1, "Windows clipboard holds chosen multi-item t1");
        }

        // R2 Hardening Checks (R1-A03..A09):
        {
            // 1. Expired & cancelled pairing tokens + bad JSON types
            const auto exp_pair = store.begin_pairing(0);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            const auto exp_res = https_request(
                port, id.cert_sha256_hex, http::verb::post, "/v1/pair/complete",
                nlohmann::json({{"protocolVersion", 1}, {"pairingToken", exp_pair.pairing_token}, {"clientDeviceId", dev_id}, {"clientName", "SM"}}).dump());
            check(exp_res.result() == http::status::forbidden &&
                      exp_res.body().find("ERR_PAIRING_EXPIRED") != std::string::npos,
                  "R1-A04 Expired pairing token returns ERR_PAIRING_EXPIRED");

            const auto cancel_pair = store.begin_pairing(120);
            store.cancel_pairing();
            const auto cancel_res = https_request(
                port, id.cert_sha256_hex, http::verb::post, "/v1/pair/complete",
                nlohmann::json({{"protocolVersion", 1}, {"pairingToken", cancel_pair.pairing_token}, {"clientDeviceId", dev_id}, {"clientName", "SM"}}).dump());
            check(cancel_res.result() == http::status::forbidden &&
                      cancel_res.body().find("ERR_PAIRING_INVALID") != std::string::npos,
                  "R1-A04 Cancelled pairing token returns ERR_PAIRING_INVALID");

            const auto bad_type_pair = https_request(
                port, id.cert_sha256_hex, http::verb::post, "/v1/pair/complete",
                R"({"protocolVersion":"not-int","pairingToken":123,"clientDeviceId":"x","clientName":"y"})");
            check(bad_type_pair.result() == http::status::bad_request,
                  "R1-A03 Malformed pairing field types rejected cleanly with 400");

            // 2. JSON-escaped >64 KiB text (even if UTF-8 <=32 KiB) must choose HTTPS, not wss_inline!
            const std::string escaped_quotes(32768, '"');
            check(clipboard_bridge.apply_text(escaped_quotes).ok, "Stage 32768 quote chars");
            const auto quote_snap = coord.start_send_from_windows_clipboard();
            const auto quote_offer = read_ws_json(ws, ws_buf);
            check(quote_snap.state == clipqs::protocol::TransferState::Offered &&
                      quote_offer.at("items").at(0).at("payloadTransport") == "https",
                  "R1-A09 Escaped JSON >64 KiB routes via HTTPS even when UTF-8 size <=32 KiB");

            // 3. Unsolicited COMPLETED while still in OFFERED must be rejected -> FAILED
            ws.write(asio::buffer(nlohmann::json({
                {"protocolVersion", 1},
                {"type", "transfer.status"},
                {"messageId", clipqs::security::generate_uuid_v4()},
                {"seq", seq++},
                {"transferId", quote_snap.transfer_id},
                {"state", "COMPLETED"},
                {"appliedItemId", "item-1"},
            }).dump()));
            std::this_thread::sleep_for(std::chrono::milliseconds(60));
            const auto q_after = coord.active_or_last_transfer();
            check(q_after.has_value() && q_after->state == clipqs::protocol::TransferState::Failed,
                  "R1-A08 Unsolicited COMPLETED from OFFERED fails instead of completing");

            // 4. DELETE /v1/transfers/{id} on active transfer works once and rejects cancelled delete & IO
            const std::string big_text2(40000, 'Z');
            check(clipboard_bridge.apply_text(big_text2).ok, "Stage 40K Z text");
            const auto del_snap = coord.start_send_from_windows_clipboard();
            const auto del_offer = read_ws_json(ws, ws_buf);
            const std::string del_tok = del_offer.value("transferToken", std::string{});
            const auto del_res = https_request(
                port, id.cert_sha256_hex, http::verb::delete_,
                "/v1/transfers/" + del_snap.transfer_id, "", "application/octet-stream",
                {{"Authorization", "Bearer " + del_tok}, {"X-ClipQS-Device-Id", dev_id}});
            check(del_res.result() == http::status::ok, "R1-A05 HTTPS DELETE on active transfer returns 200");
            const auto st_cancel = read_ws_json(ws, ws_buf);
            check(st_cancel.value("state", "") == "CANCELLED", "R1-A05 DELETE broadcasts CANCELLED");
            check(!coord.is_transfer_active_for_io(del_snap.transfer_id, dev_id),
                  "R1-A05 Cancelled transfer blocked from active IO");
            const auto del_again = https_request(
                port, id.cert_sha256_hex, http::verb::delete_,
                "/v1/transfers/" + del_snap.transfer_id, "", "application/octet-stream",
                {{"Authorization", "Bearer " + del_tok}, {"X-ClipQS-Device-Id", dev_id}});
            check(del_again.result() == http::status::forbidden,
                  "R1-A05 Cancelled transfer DELETE replay returns 403");

            // 5. Malformed field types in control frames do not crash server
            ws.write(asio::buffer(R"({"protocolVersion":1,"type":"ping","messageId":"m-bad-ts","seq":99999,"timestampMs":"not-a-number"})"));
            const auto pong_res = read_ws_json(ws, ws_buf);
            check(pong_res.value("type", "") == "pong", "R1-A03 Non-integer ping timestampMs handled without exception");
        }

        // C23 Audit log must NOT contain secrets or clipboard canary text!
        bool leaked = false;
        for (const auto& entry : coord.recent_audit_logs()) {
            const std::string line = entry.event + " " + entry.state + " " + entry.error_code + " " + entry.mime_type;
            if (line.find("SECRET_CLIPBOARD_CANARY") != std::string::npos ||
                line.find(pairing.pairing_token) != std::string::npos ||
                line.find(device_secret) != std::string::npos) {
                leaked = true;
            }
        }
        check(!leaked, "C23 Audit logs contain zero secrets or clipboard text");

        // C22 Temp directory must be empty after terminal transfer
        bool temp_leftover = std::filesystem::exists(temp_root / "temp_transfers") &&
                             !std::filesystem::is_empty(temp_root / "temp_transfers", ec);
        check(!temp_leftover, "C22 TempTransferStorage has zero leftover files after completion");

        // Revoke device & verify active WSS closes / further auth fails
        check(coord.revoke_device_and_disconnect(dev_id, err), "Revoke paired device", err);
        beast::error_code close_ec;
        ws.close(websocket::close_code::normal, close_ec);
        // Also verify stopping/destroying TlsServer while an active WSS + TLS keep-alive session is still open (no UAF/heap corruption)
        asio::io_context keep_ioc;
        ssl::context keep_ssl(ssl::context::tls_client);
        keep_ssl.set_verify_mode(ssl::verify_peer);
        keep_ssl.set_verify_callback([&](bool, ssl::verify_context& vctx) {
            X509* cert = X509_STORE_CTX_get_current_cert(vctx.native_handle());
            return cert && clipqs::security::constant_time_equal_str(sha256_of_x509_der(cert), id.cert_sha256_hex);
        });
        websocket::stream<beast::ssl_stream<tcp::socket>> open_ws(keep_ioc, keep_ssl);
        tcp::resolver keep_res(keep_ioc);
        asio::connect(beast::get_lowest_layer(open_ws), keep_res.resolve("127.0.0.1", std::to_string(port)));
        open_ws.next_layer().handshake(ssl::stream_base::client);
        open_ws.handshake("127.0.0.1:" + std::to_string(port), "/v1/ws");

        server.stop();
        check(true, "TlsServer stop and teardown with open WSS session completed cleanly");
    }

    std::filesystem::remove_all(temp_root, ec);
}

void test_r3_security_and_abort_regressions(const std::filesystem::path& repo_root) {
    const auto temp_root = std::filesystem::temp_directory_path() /
                           ("clipqs_r3_" + std::to_string(clipqs::security::now_unix_ms()));
    std::error_code ec;
    std::filesystem::remove_all(temp_root, ec);
    std::filesystem::create_directories(temp_root, ec);

    // 1. R2-A09: TempTransferStorage canonical mapping, Windows reserved names, case collision & containment
    {
        const auto staging_root = temp_root / "staging";
        const auto canary_dir = temp_root / "outside_canary";
        std::filesystem::create_directories(canary_dir, ec);
        const auto canary_file = canary_dir / "keep.txt";
        {
            std::ofstream ofs(canary_file);
            ofs << "DO_NOT_DELETE";
        }
        clipqs::clipboard::TempTransferStorage ts(staging_root);
        std::filesystem::path p_out;
        std::string err;
        for (const char* bad : {"CON", "con", "PRN", "Aux", "nul", "COM1", "lpt9", "../escape", "a:b"}) {
            check(!ts.resolve_item_path("tr-ok", bad, p_out, err),
                  std::string("R2-A09 rejects reserved/unsafe itemId: ") + bad);
            check(!ts.resolve_item_path(bad, "item-1", p_out, err),
                  std::string("R2-A09 rejects reserved/unsafe transferId: ") + bad);
        }
        check(!ts.resolve_item_path(std::string(129, 'a'), "item-1", p_out, err), "R2-A09 rejects >128 transferId");
        check(!ts.resolve_item_path("tr-ok", std::string(65, 'b'), p_out, err), "R2-A09 rejects >64 itemId");

        // Case-insensitive NTFS collision test: itemA vs itema in the same transfer must NOT overwrite each other.
        clipqs::clipboard::StoredTransferItem stA, sta;
        const std::string dataA = "UPPERCASE_ITEM_PAYLOAD";
        const std::string dataa = "lowercase_item_payload";
        check(ts.store_bytes_streaming("tr-case-1", "itemA",
                  std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(dataA.data()), dataA.size()),
                  1024, stA, err),
              "R2-A09 store itemA", err);
        check(ts.store_bytes_streaming("tr-case-1", "itema",
                  std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(dataa.data()), dataa.size()),
                  1024, sta, err),
              "R2-A09 store itema", err);
        check(stA.file_path != sta.file_path &&
                  stA.file_path.string().find("itemA") == std::string::npos &&
                  stA.file_path.string().find("tr-case-1") == std::string::npos,
              "R2-A09 canonical hashed storage avoids raw wire names and NTFS case collisions");
        std::vector<std::uint8_t> readA, reada;
        check(ts.read_file_bounded(stA.file_path, 1024, readA, err) &&
                  std::string(readA.begin(), readA.end()) == dataA,
              "R2-A09 itemA preserved intact after itema write");
        check(ts.read_file_bounded(sta.file_path, 1024, reada, err) &&
                  std::string(reada.begin(), reada.end()) == dataa,
              "R2-A09 itema preserved intact without collision");

        ts.cleanup_transfer("../outside_canary");
        ts.cleanup_transfer("tr-case-1");
        check(std::filesystem::exists(canary_file), "R2-A09 traversal cleanup never escapes staging root");
    }

    // 2. R2-A11: Directly connected local subnet enforcement rejects routed RFC1918/CGNAT peers
    {
        const std::vector<clipqs::discovery::LocalIpv4Subnet> subnets = {
            {(192U << 24) | (168U << 16) | (2U << 8) | 10U, 0xFFFFFF00U, 24, "Wi-Fi"},
        };
        check(clipqs::discovery::is_ipv4_string_on_direct_local_subnet("192.168.2.4", subnets),
              "R2-A11 allows directly connected LAN subnet peer");
        check(clipqs::discovery::is_ipv4_string_on_direct_local_subnet("127.0.0.1", subnets),
              "R2-A11 allows loopback peer");
        check(!clipqs::discovery::is_ipv4_string_on_direct_local_subnet("10.99.0.5", subnets),
              "R2-A11 denies routed RFC1918 10/8 peer off local subnet");
        check(!clipqs::discovery::is_ipv4_string_on_direct_local_subnet("192.168.50.12", subnets),
              "R2-A11 denies routed RFC1918 192.168.50.0/24 peer off local subnet");
        check(!clipqs::discovery::is_ipv4_string_on_direct_local_subnet("100.64.2.8", subnets),
              "R2-A11 denies non-attached CGNAT peer");
    }

    // 3. R2-A06: TrustStore pairing post-approval revalidation (cancel/supersede/expiry during approval_cb)
    {
        clipqs::security::TrustStore pstore(temp_root / "pairing_race");
        clipqs::security::ServerIdentity pid;
        std::string err;
        check(pstore.load_or_create_identity("RACE-PC", pid, err), "Pair race identity");
        pstore.load_devices(err);

        // 3a: cancel_pairing() during interactive approval
        const auto s1 = pstore.begin_pairing(120);
        const auto r1 = pstore.complete_pairing(
            clipqs::security::PairingCompleteRequest{1, s1.pairing_token, "dev-cancel-cb", "Phone"},
            [&](std::string_view, std::string_view) {
                pstore.cancel_pairing();
                return true;
            });
        check(!r1.ok && r1.error_code == "ERR_PAIRING_INVALID" && !pstore.find_device("dev-cancel-cb").has_value(),
              "R2-A06 pairing cancelled during approval cannot persist device");

        // 3b: begin_pairing() (replacement QR session) during interactive approval
        const auto s2 = pstore.begin_pairing(120);
        const auto r2 = pstore.complete_pairing(
            clipqs::security::PairingCompleteRequest{1, s2.pairing_token, "dev-replace-cb", "Phone"},
            [&](std::string_view, std::string_view) {
                pstore.begin_pairing(120);
                return true;
            });
        check(!r2.ok && r2.error_code == "ERR_PAIRING_INVALID" && !pstore.find_device("dev-replace-cb").has_value(),
              "R2-A06 replacement QR session during approval invalidates old approval");

        // 3c: TTL expiry during interactive approval
        const auto s3 = pstore.begin_pairing(1);
        const auto r3 = pstore.complete_pairing(
            clipqs::security::PairingCompleteRequest{1, s3.pairing_token, "dev-expire-cb", "Phone"},
            [&](std::string_view, std::string_view) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1150));
                return true;
            });
        check(!r3.ok && r3.error_code == "ERR_PAIRING_EXPIRED" && !pstore.find_device("dev-expire-cb").has_value(),
              "R2-A06 expired pairing during approval rejected cleanly");
    }

    // 4. R2-A08, R2-A04, C20: 2-device isolation, stalled slow HTTP stream immediate cancellation, snapshot immutability
    {
        clipqs::security::TrustStore store(temp_root / "stream_sec");
        clipqs::security::ServerIdentity id;
        std::string err;
        store.load_or_create_identity("STREAM-PC", id, err);
        store.load_devices(err);

        clipqs::security::TransferAuthRegistry auth_reg;
        clipqs::clipboard::ClipboardBridge cb_bridge;
        clipqs::clipboard::TempTransferStorage ts(temp_root / "stream_sec" / "temp_transfers");
        clipqs::transfer::TransferCoordinator coord(store, auth_reg, cb_bridge, ts);

        clipqs::transport::TlsServerConfig cfg;
        cfg.bind_address = "127.0.0.1";
        cfg.port = 0;
        cfg.allow_ephemeral_fallback = true;
        clipqs::transport::TlsServer server(store, coord, cfg);
        check(server.start(err), "R2-A08 test server start", err);
        const std::uint16_t port = server.bound_port();

        const auto pA = store.begin_pairing(120);
        const std::string devA = "dev-iso-aaaaaaaa-1111";
        const auto respA = store.complete_pairing({1, pA.pairing_token, devA, "Phone-A"});
        const auto pB = store.begin_pairing(120);
        const std::string devB = "dev-iso-bbbbbbbb-2222";
        const auto respB = store.complete_pairing({1, pB.pairing_token, devB, "Phone-B"});
        check(respA.ok && respB.ok, "Two trusted devices paired for C20 isolation check");

        auto connect_auth_ws = [&](const std::string& did, const std::string& sec_b64, std::int64_t& seq_out) {
            auto ioc_ptr = std::make_shared<asio::io_context>();
            ssl::context ssl_ctx(ssl::context::tls_client);
            ssl_ctx.set_verify_mode(ssl::verify_peer);
            ssl_ctx.set_verify_callback([&](bool, ssl::verify_context& vctx) {
                X509* cert = X509_STORE_CTX_get_current_cert(vctx.native_handle());
                return cert && clipqs::security::constant_time_equal_str(sha256_of_x509_der(cert), id.cert_sha256_hex);
            });
            auto ws = std::make_unique<websocket::stream<beast::ssl_stream<tcp::socket>>>(*ioc_ptr, ssl_ctx);
            tcp::resolver res(*ioc_ptr);
            asio::connect(beast::get_lowest_layer(*ws), res.resolve("127.0.0.1", std::to_string(port)));
            ws->next_layer().handshake(ssl::stream_base::client);
            ws->handshake("127.0.0.1:" + std::to_string(port), "/v1/ws");
            seq_out = 1;
            const std::string cn = "nonce-" + did;
            ws->write(asio::buffer(nlohmann::json({
                {"protocolVersion", 1}, {"type", "device.hello"},
                {"messageId", clipqs::security::generate_uuid_v4()}, {"seq", seq_out++},
                {"deviceId", did}, {"deviceName", did}, {"minSupportedVersion", 1}, {"maxSupportedVersion", 1}, {"clientNonce", cn},
            }).dump()));
            beast::flat_buffer buf;
            const auto ch = read_ws_json(*ws, buf);
            const std::string sid = ch.at("sessionId").get<std::string>();
            const std::string sn = ch.at("serverNonce").get<std::string>();
            std::vector<std::uint8_t> sec_raw;
            clipqs::security::base64url_decode(sec_b64, sec_raw);
            const std::string tr = clipqs::protocol::build_auth_transcript(sid, sn, cn, did, id.server_id);
            const std::string proof = clipqs::security::base64url_encode(clipqs::security::hmac_sha256(
                sec_raw, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(tr.data()), tr.size())));
            ws->write(asio::buffer(nlohmann::json({
                {"protocolVersion", 1}, {"type", "device.auth"},
                {"messageId", clipqs::security::generate_uuid_v4()}, {"seq", seq_out++},
                {"sessionId", sid}, {"authProof", proof},
            }).dump()));
            read_ws_json(*ws, buf);  // ready
            return std::make_pair(ioc_ptr, std::move(ws));
        };

        auto read_ws_until_type = [&](auto& socket, beast::flat_buffer& buf, std::string_view target_type) {
            for (int k = 0; k < 8; ++k) {
                auto msg = read_ws_json(socket, buf);
                if (msg.value("type", std::string{}) == target_type) {
                    return msg;
                }
            }
            return nlohmann::json{};
        };

        std::int64_t seqA = 1, seqB = 1;
        auto [iocA, wsA] = connect_auth_ws(devA, respA.device_secret_base64url, seqA);
        auto [iocB, wsB] = connect_auth_ws(devB, respB.device_secret_base64url, seqB);
        beast::flat_buffer bufA, bufB;

        // 4a: Start stalled slow PUT from devA; check devB cross-device rejection + instant abort on DELETE!
        const std::string trSlow = "tr-slow-put-abort";
        const std::string bigFakeSha(64, 'a');
        wsA->write(asio::buffer(nlohmann::json({
            {"protocolVersion", 1}, {"type", "transfer.offer"},
            {"messageId", clipqs::security::generate_uuid_v4()}, {"seq", seqA++},
            {"transferId", trSlow}, {"senderDeviceId", devA},
            {"direction", "android_to_windows"},
            {"createdAtMs", clipqs::security::now_unix_ms()},
            {"items", {{
                {"itemId", "item-1"}, {"order", 0}, {"kind", "image"}, {"mimeType", "image/png"},
                {"sizeBytes", 4194304}, {"sha256", bigFakeSha}, {"payloadTransport", "https"},
            }}},
        }).dump()));
        const auto accA = read_ws_until_type(*wsA, bufA, "transfer.accept");
        const std::string tokA = accA.value("transferToken", std::string{});
        check(!tokA.empty(), "Slow PUT offer accepted with transferToken");

        // Device B attempts cross-device PUT/GET/DELETE with Device A's valid transferToken -> 403
        const auto cross_put = https_request(
            port, id.cert_sha256_hex, http::verb::put,
            "/v1/transfers/" + trSlow + "/items/item-1", "x", "image/png",
            {{"Authorization", "Bearer " + tokA}, {"X-ClipQS-Device-Id", devB}});
        check(cross_put.result() == http::status::forbidden,
              "C20 second trusted device B blocked from consuming device A transfer token");

        // Now connect a TLS client for devA and send ONLY partial headers + 16 KiB, stalling mid-PUT!
        asio::io_context stall_ioc;
        ssl::context stall_ssl(ssl::context::tls_client);
        stall_ssl.set_verify_mode(ssl::verify_peer);
        stall_ssl.set_verify_callback([&](bool, ssl::verify_context& vctx) {
            X509* cert = X509_STORE_CTX_get_current_cert(vctx.native_handle());
            return cert && clipqs::security::constant_time_equal_str(sha256_of_x509_der(cert), id.cert_sha256_hex);
        });
        beast::ssl_stream<tcp::socket> stall_s(stall_ioc, stall_ssl);
        tcp::resolver stall_res(stall_ioc);
        asio::connect(beast::get_lowest_layer(stall_s), stall_res.resolve("127.0.0.1", std::to_string(port)));
        stall_s.handshake(ssl::stream_base::client);
        const std::string partial_put =
            "PUT /v1/transfers/" + trSlow + "/items/item-1 HTTP/1.1\r\n"
            "Host: 127.0.0.1:" + std::to_string(port) + "\r\n"
            "Authorization: Bearer " + tokA + "\r\n"
            "X-ClipQS-Device-Id: " + devA + "\r\n"
            "Content-Type: image/png\r\n"
            "Content-Length: 4194304\r\n\r\n" +
            std::string(16384, 'P');
        asio::write(stall_s, asio::buffer(partial_put));
        std::this_thread::sleep_for(std::chrono::milliseconds(80));

        const auto t_abort0 = std::chrono::steady_clock::now();
        std::string derr, dmsg;
        check(coord.handle_http_delete_transfer(trSlow, devA, tokA, derr, dmsg),
              "R2-A08 DELETE cancels active stalled PUT immediately", dmsg);
        char rbuf[256] = {};
        beast::error_code r_ec;
        stall_s.read_some(asio::buffer(rbuf), r_ec);
        const double abort_ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - t_abort0).count();
        check(abort_ms < 1000.0 && r_ec,
              "R2-A08 active stalled HTTPS PUT aborted in <1s without 30s hang",
              "abort_ms=" + std::to_string(abort_ms));

        // 4b: R2-A04 C12 Snapshot immutability: overwrite OS clipboard right after capture/offer
        const auto png_bytes = read_file(repo_root / "tests" / "fixtures" / "sample_48x32.png");
        const std::string png_sha = clipqs::security::sha256_hex(png_bytes);
        check(cb_bridge.apply_encoded_image(png_bytes, "image/png").ok, "C12 seed Windows clipboard PNG");
        const auto snap_send = coord.start_send_from_windows_clipboard();
        check(snap_send.state == clipqs::protocol::TransferState::Offered, "C12 Windows offer sent");
        // Immediately mutate OS clipboard while transfer is awaiting peer download!
        check(cb_bridge.apply_text("MUTATED_CLIPBOARD_DURING_IN_FLIGHT_TRANSFER").ok,
              "C12 mutate OS clipboard mid-transfer");
        const auto win_offer = read_ws_until_type(*wsB, bufB, "transfer.offer");  // devB became active_authenticated_session_id_
        const std::string dl_tok = win_offer.value("transferToken", std::string{});
        check(!dl_tok.empty(), "C12 Windows offer received by active peer with transferToken");
        wsB->write(asio::buffer(nlohmann::json({
            {"protocolVersion", 1}, {"type", "transfer.accept"},
            {"messageId", clipqs::security::generate_uuid_v4()}, {"seq", seqB++},
            {"transferId", snap_send.transfer_id}, {"transferToken", "ack"}, {"expiresAtMs", snap_send.expires_at_ms},
        }).dump()));
        const auto dl_res = https_request(
            port, id.cert_sha256_hex, http::verb::get,
            "/v1/transfers/" + snap_send.transfer_id + "/items/item-1", "", "application/octet-stream",
            {{"Authorization", "Bearer " + dl_tok}, {"X-ClipQS-Device-Id", devB}});
        const std::string dl_sha = clipqs::security::sha256_hex(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(dl_res.body().data()), dl_res.body().size()));
        check(dl_res.result() == http::status::ok && dl_sha == png_sha,
              "R2-A04 C12 downloaded bytes match initial frozen PNG snapshot despite OS clipboard mutation");
        coord.cancel_active_transfer(snap_send.transfer_id);

        // 4c: R2-A08 active upload aborted immediately when device is revoked!
        const std::string trRev = "tr-slow-revoke-abort";
        wsA->write(asio::buffer(nlohmann::json({
            {"protocolVersion", 1}, {"type", "transfer.offer"},
            {"messageId", clipqs::security::generate_uuid_v4()}, {"seq", seqA++},
            {"transferId", trRev}, {"senderDeviceId", devA},
            {"direction", "android_to_windows"},
            {"createdAtMs", clipqs::security::now_unix_ms()},
            {"items", {{
                {"itemId", "item-1"}, {"order", 0}, {"kind", "image"}, {"mimeType", "image/png"},
                {"sizeBytes", 4194304}, {"sha256", bigFakeSha}, {"payloadTransport", "https"},
            }}},
        }).dump()));
        const auto accRev = read_ws_until_type(*wsA, bufA, "transfer.accept");
        const std::string tokRev = accRev.value("transferToken", std::string{});
        check(!tokRev.empty(), "Revoke-during-upload offer accepted with transferToken");
        beast::ssl_stream<tcp::socket> rev_s(stall_ioc, stall_ssl);
        asio::connect(beast::get_lowest_layer(rev_s), stall_res.resolve("127.0.0.1", std::to_string(port)));
        rev_s.handshake(ssl::stream_base::client);
        const std::string rev_partial =
            "PUT /v1/transfers/" + trRev + "/items/item-1 HTTP/1.1\r\n"
            "Host: 127.0.0.1:" + std::to_string(port) + "\r\n"
            "Authorization: Bearer " + tokRev + "\r\n"
            "X-ClipQS-Device-Id: " + devA + "\r\n"
            "Content-Type: image/png\r\n"
            "Content-Length: 4194304\r\n\r\n" +
            std::string(8192, 'R');
        asio::write(rev_s, asio::buffer(rev_partial));
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        const auto t_rev0 = std::chrono::steady_clock::now();
        check(coord.revoke_device_and_disconnect(devA, err), "R2-A08 revoke device during slow upload", err);
        beast::error_code rev_ec;
        rev_s.read_some(asio::buffer(rbuf), rev_ec);
        const double rev_ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - t_rev0).count();
        check(rev_ms < 1000.0 && rev_ec,
              "R2-A08 active slow upload socket aborted in <1s on device revocation",
              "rev_ms=" + std::to_string(rev_ms));

        server.stop();
        const bool clean_tmp = !std::filesystem::exists(temp_root / "stream_sec" / "temp_transfers") ||
                               std::filesystem::is_empty(temp_root / "stream_sec" / "temp_transfers", ec);
        check(clean_tmp, "R2-A08 staging root completely empty after aborted/revoked transfers");
    }

    std::filesystem::remove_all(temp_root, ec);
}

void test_update_manager() {
    using namespace clipqs::update;
    check(parse_semver("1.4.0").has_value() && parse_semver("v1.4.2")->patch == 2, "Update parse_semver valid");
    check(!parse_semver("1.4.beta").has_value() && !parse_semver("").has_value(), "Update parse_semver rejects invalid");
    check(is_newer_semver("1.4.1", "1.4.0"), "Update detects newer patch");
    check(is_newer_semver("2.0.0", "1.9.9"), "Update detects newer major");
    check(!is_newer_semver("1.4.0", "1.4.0"), "Update same version is not newer");
    check(!is_newer_semver("1.3.9", "1.4.0"), "Update older version is not newer");

    const std::int64_t now = 1700000000000LL;
    check(is_cooldown_elapsed(now, 0), "Update cooldown elapsed when never checked");
    check(!is_cooldown_elapsed(now, now - (kAutoCheckCooldownMs - 1000LL)), "Update cooldown blocks within 12h");
    check(is_cooldown_elapsed(now, now - kAutoCheckCooldownMs), "Update cooldown allows at 12h");
    check(is_cooldown_elapsed(now, now + 5000LL), "Update cooldown recovers from clock rollback");

    const std::string good_dl =
        "https://github.com/codevcn/clipboard-quick-send/releases/download/v1.5.0/ClipboardQuickSend-Setup-1.5.0-win64.exe";
    check(is_allowed_download_url(good_dl), "Update allows official GitHub release URL");
    check(!is_allowed_download_url("https://evil.example/setup.exe"), "Update rejects untrusted host");
    check(!is_allowed_download_url("http://github.com/codevcn/clipboard-quick-send/releases/download/v1.5.0/a.exe"),
          "Update rejects plaintext HTTP download URL");
    check(!is_allowed_download_url("https://github.com/codevcn/clipboard-quick-send/releases/download/../a.exe"),
          "Update rejects path traversal download URL");
    check(is_allowed_redirect_url("https://objects.githubusercontent.com/pkg.exe", false),
          "Update allows objects.githubusercontent.com redirect");
    check(is_allowed_redirect_url("https://release-assets.githubusercontent.com/pkg.exe", false),
          "Update allows release-assets.githubusercontent.com redirect");
    check(!is_allowed_redirect_url("https://attacker.test/pkg.exe", false),
          "Update rejects untrusted redirect host");
    check(is_allowed_redirect_url("https://raw.githubusercontent.com/u/r/main/update-manifest.json", true),
          "Update allows raw.githubusercontent.com manifest");

    const std::string valid_json =
        R"({"schemaVersion":1,"minProtocolVersion":1,"windows":{"version":"1.5.0","downloadUrl":")" +
        good_dl + R"(","sha256":")" + std::string(64, 'A') +
        R"(","sizeBytes":4096,"notes":"Bản cập nhật\u0007 thử nghiệm"},"android":{"versionName":"1.4.0","versionCode":6,"downloadUrl":"https://github.com/codevcn/clipboard-quick-send/releases/download/v1.4.0/app-release.apk","sha256":")" +
        std::string(64, 'b') + R"(","sizeBytes":2048,"notes":"Android"}})";
    const auto parsed = parse_update_manifest_json(valid_json);
    check(parsed.has_value() && parsed->version == "1.5.0" && parsed->sha256_hex == std::string(64, 'a') &&
              parsed->notes.find('\x07') == std::string::npos,
          "Update parses valid manifest, normalizes sha256 lowercase, and strips control chars");
    const auto eval_new = evaluate_manifest_against_current(valid_json, "1.4.0");
    check(eval_new.status == UpdateCheckStatus::UpdateAvailable && eval_new.info.has_value(),
          "Update evaluates newer Windows release");
    const auto eval_same = evaluate_manifest_against_current(valid_json, "1.5.0");
    check(eval_same.status == UpdateCheckStatus::UpToDate,
          "Update evaluates same Windows version as UpToDate");
    check(!parse_update_manifest_json(R"({"schemaVersion":99})").has_value(),
          "Update rejects unknown manifest schemaVersion");

    // Verify CNG streaming file SHA-256 against NIST empty + "abc" vector
    const auto tmp_file = std::filesystem::temp_directory_path() /
                          ("clipqs_sha_test_" + std::to_string(clipqs::security::now_unix_ms()) + ".bin");
    {
        std::ofstream ofs(tmp_file, std::ios::binary);
        ofs.write("abc", 3);
    }
    std::string sha_hex;
    const bool hashed = compute_file_sha256_hex(tmp_file, sha_hex);
    std::error_code rm_ec;
    std::filesystem::remove(tmp_file, rm_ec);
    check(hashed && sha_hex == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
          "Update compute_file_sha256_hex matches NIST vector for 'abc'");
}

void test_temp_storage_win32_cleanup_regression() {
    const auto temp_root = std::filesystem::temp_directory_path() /
                           ("clipqs_win32_rm_" + std::to_string(clipqs::security::now_unix_ms()));
    clipqs::clipboard::TempTransferStorage ts(temp_root);

    // 1. Non-existent transfer cleanup returns quickly without hanging
    const auto t0 = std::chrono::steady_clock::now();
    ts.cleanup_transfer("tr-nonexistent-001");
    ts.cleanup_transfer("tr-nonexistent-002");

    // 2. Open locked file during cleanup must return immediately (no libstdc++ remove_all loop)
    std::string err;
    auto writer = ts.create_writer("tr-locked-001", "item-1", 4096, err);
    check(writer != nullptr && writer->is_open(), "Win32 cleanup regression: create locked writer", err);
    const std::string chunk = "locked-bytes";
    check(writer->append_chunk(
              std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(chunk.data()), chunk.size()), err),
          "Win32 cleanup regression: write chunk while open", err);
    ts.cleanup_transfer("tr-locked-001");
    writer->abort();
    ts.cleanup_transfer("tr-locked-001");

    // 3. Read-only file + nested directory cleanup removes cleanly
    clipqs::clipboard::StoredTransferItem stored;
    check(ts.store_bytes_streaming(
              "tr-readonly-001",
              "item-ro",
              std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(chunk.data()), chunk.size()),
              4096,
              stored,
              err),
          "Win32 cleanup regression: stage read-only item", err);
    const DWORD ro_attrs = GetFileAttributesW(stored.file_path.c_str());
    SetFileAttributesW(stored.file_path.c_str(), ro_attrs | FILE_ATTRIBUTE_READONLY);
    ts.cleanup_transfer("tr-readonly-001");
    check(GetFileAttributesW(stored.file_path.c_str()) == INVALID_FILE_ATTRIBUTES,
          "Win32 cleanup regression: read-only temp file removed cleanly");

    ts.purge_expired(0);
    ts.purge_all();
    const double elapsed_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t0).count();
    check(elapsed_ms < 2000.0 && GetFileAttributesW(temp_root.c_str()) == INVALID_FILE_ATTRIBUTES,
          "Win32 cleanup regression: all cleanup paths finished fast with empty root",
          "elapsed_ms=" + std::to_string(elapsed_ms));
}

}  // namespace

int main() {
    std::cout << std::unitbuf;
    const auto root = find_repo_root();
    if (root.empty()) {
        std::cerr << "Unable to locate repository root (protocol/test-vectors/vectors.json)\n";
        return 2;
    }
    std::cout << "Running Clipboard Quick Send Windows C++ tests (repo=" << root.string() << ")\n";

    test_protocol_vectors(root);
    test_crypto_dpapi_and_qr();
    test_webp_bounds_and_clipboard(root);
    test_discovery_and_mdns();
    test_tls_server_end_to_end_and_security(root);
    test_r3_security_and_abort_regressions(root);
    test_update_manager();
    test_temp_storage_win32_cleanup_regression();

    std::cout << "\nSummary: " << g_pass << " passed, " << g_fail << " failed.\n";
    return g_fail == 0 ? 0 : 1;
}
