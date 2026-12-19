#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace clipqs::discovery {

struct MdnsServiceInfo {
    std::string server_id;
    std::string server_name;
    std::string server_host;         // e.g. clipqs-a1b2c3d4.local
    std::string cert_sha256_prefix;  // first 16 hex chars only (no secrets)
    std::string primary_ipv4;        // optional primary LAN IPv4
    std::uint16_t port = 48721;
};

class MdnsAdvertiser {
public:
    MdnsAdvertiser();
    ~MdnsAdvertiser();

    MdnsAdvertiser(const MdnsAdvertiser&) = delete;
    MdnsAdvertiser& operator=(const MdnsAdvertiser&) = delete;

    bool start(const MdnsServiceInfo& info, std::string& out_error);
    void stop();

    bool is_registered() const;
    std::string registered_instance_name() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace clipqs::discovery
