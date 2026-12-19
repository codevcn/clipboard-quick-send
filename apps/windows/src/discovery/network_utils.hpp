#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace clipqs::discovery {

struct LanEndpoint {
    std::string ip;
    std::string friendly_name;
    std::string description;
    bool is_wireless = false;
    bool is_virtual_adapter = false;
    int priority_score = 0;
};

struct LocalIpv4Subnet {
    std::uint32_t address_host_order = 0;
    std::uint32_t mask_host_order = 0;
    std::uint8_t prefix_length = 0;
    std::string interface_name;
};

// Enumerates active IPv4 LAN endpoints via GetAdaptersAddresses, ranked so Wi-Fi/Ethernet
// and RFC1918 LAN/Hotspot addresses appear before virtual/VPN interfaces.
std::vector<LanEndpoint> enumerate_lan_ipv4_endpoints();

// Enumerates active local interface IPv4 subnets (excluding down/tunnel/loopback adapters).
std::vector<LocalIpv4Subnet> enumerate_local_ipv4_subnets();

// Returns true iff peer is loopback (127.0.0.0/8) or shares an on-link subnet mask with an active local adapter.
bool is_ipv4_on_direct_local_subnet(
    std::uint32_t peer_host_order,
    const std::vector<LocalIpv4Subnet>& subnets);

// Convenience string helper for dotted IPv4 address check against supplied local subnets.
bool is_ipv4_string_on_direct_local_subnet(
    const std::string& ipv4_str,
    const std::vector<LocalIpv4Subnet>& subnets);

// Returns deduplicated ranked IP strings (at most max_count).
std::vector<std::string> preferred_lan_ips(std::size_t max_count = 4);

struct FirewallRuleStatus {
    bool checked = false;
    bool rule_present = false;
    bool enabled = false;
    std::string summary;
};

// Queries Windows Defender Firewall status for Clipboard Quick Send LAN rule (read-only, hidden process).
FirewallRuleStatus query_windows_firewall_rule_status();

}  // namespace clipqs::discovery
