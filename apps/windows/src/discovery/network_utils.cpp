#include "discovery/network_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <vector>

namespace clipqs::discovery {
namespace {

std::string wide_to_utf8(const wchar_t* wstr) {
    if (!wstr || !*wstr) {
        return {};
    }
    int needed = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) {
        return {};
    }
    std::string out(static_cast<std::size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

bool contains_virtual_keyword(const std::string& lower_text) {
    static constexpr const char* kKeywords[] = {
        "hyper-v", "vethernet", "wsl", "virtualbox", "vmware", "virtual",
        "tap-", "tun", "wireguard", "tailscale", "zerotier", "openvpn",
        "nordlynx", "hamachi", "radmin", "km-test", "loopback", "bluetooth"
    };
    for (const char* kw : kKeywords) {
        if (lower_text.find(kw) != std::string::npos) {
            return true;
        }
    }
    return false;
}

bool is_rfc1918_ipv4(std::uint32_t host_order_ip) {
    const std::uint8_t b1 = static_cast<std::uint8_t>((host_order_ip >> 24) & 0xFF);
    const std::uint8_t b2 = static_cast<std::uint8_t>((host_order_ip >> 16) & 0xFF);
    if (b1 == 10) {
        return true;
    }
    if (b1 == 172 && b2 >= 16 && b2 <= 31) {
        return true;
    }
    if (b1 == 192 && b2 == 168) {
        return true;
    }
    return false;
}

bool is_excluded_ipv4(std::uint32_t host_order_ip) {
    const std::uint8_t b1 = static_cast<std::uint8_t>((host_order_ip >> 24) & 0xFF);
    const std::uint8_t b2 = static_cast<std::uint8_t>((host_order_ip >> 16) & 0xFF);
    if (b1 == 0 || b1 == 127) {
        return true;
    }
    if (b1 == 169 && b2 == 254) {
        return true;
    }
    if (b1 >= 224) {
        return true;
    }
    return false;
}

}  // namespace

std::vector<LanEndpoint> enumerate_lan_ipv4_endpoints() {
    std::vector<LanEndpoint> result;

    ULONG buf_size = 32768;
    std::vector<std::uint8_t> buffer(buf_size);
    PIP_ADAPTER_ADDRESSES addresses = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data());

    const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG ret = GetAdaptersAddresses(AF_INET, flags, nullptr, addresses, &buf_size);
    if (ret == ERROR_BUFFER_OVERFLOW) {
        buffer.resize(buf_size);
        addresses = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data());
        ret = GetAdaptersAddresses(AF_INET, flags, nullptr, addresses, &buf_size);
    }
    if (ret != NO_ERROR) {
        return result;
    }

    for (auto* adapter = addresses; adapter != nullptr; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp) {
            continue;
        }
        if (adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK || adapter->IfType == IF_TYPE_TUNNEL) {
            continue;
        }

        const std::string friendly = wide_to_utf8(adapter->FriendlyName);
        const std::string desc = wide_to_utf8(adapter->Description);
        const std::string combined_lower = to_lower_ascii(friendly + " " + desc);
        const bool is_virtual = contains_virtual_keyword(combined_lower);
        const bool is_wifi = (adapter->IfType == IF_TYPE_IEEE80211);
        const bool is_eth = (adapter->IfType == IF_TYPE_ETHERNET_CSMACD);

        for (auto* unicast = adapter->FirstUnicastAddress; unicast != nullptr; unicast = unicast->Next) {
            if (!unicast->Address.lpSockaddr || unicast->Address.lpSockaddr->sa_family != AF_INET) {
                continue;
            }
            const auto* sin = reinterpret_cast<const sockaddr_in*>(unicast->Address.lpSockaddr);
            const std::uint32_t host_ip = ntohl(sin->sin_addr.s_addr);
            if (is_excluded_ipv4(host_ip)) {
                continue;
            }

            char ip_str[INET_ADDRSTRLEN] = {};
            if (!inet_ntop(AF_INET, &sin->sin_addr, ip_str, sizeof(ip_str))) {
                continue;
            }

            int score = 0;
            if (is_rfc1918_ipv4(host_ip)) {
                score += 100;
            }
            if (is_wifi) {
                score += 60;
            } else if (is_eth) {
                score += 50;
            }
            if (friendly.find("Local Area Connection*") != std::string::npos ||
                combined_lower.find("wi-fi direct") != std::string::npos ||
                combined_lower.find("hosted network") != std::string::npos) {
                // Windows Mobile Hotspot virtual adapter shares host LAN cleanly with Android peers.
                score += 40;
            } else if (is_virtual) {
                score -= 120;
            }
            if (adapter->Flags & IP_ADAPTER_DHCP_ENABLED) {
                score += 10;
            }

            LanEndpoint ep;
            ep.ip = ip_str;
            ep.friendly_name = friendly;
            ep.description = desc;
            ep.is_wireless = is_wifi;
            ep.is_virtual_adapter = is_virtual &&
                combined_lower.find("wi-fi direct") == std::string::npos;
            ep.priority_score = score;
            result.push_back(std::move(ep));
        }
    }

    std::sort(result.begin(), result.end(), [](const LanEndpoint& a, const LanEndpoint& b) {
        if (a.priority_score != b.priority_score) {
            return a.priority_score > b.priority_score;
        }
        return a.ip < b.ip;
    });
    return result;
}

std::vector<std::string> preferred_lan_ips(std::size_t max_count) {
    const auto endpoints = enumerate_lan_ipv4_endpoints();
    std::vector<std::string> ips;
    ips.reserve(max_count);
    for (const auto& ep : endpoints) {
        if (std::find(ips.begin(), ips.end(), ep.ip) == ips.end()) {
            ips.push_back(ep.ip);
            if (ips.size() >= max_count) {
                break;
            }
        }
    }
    return ips;
}

std::vector<LocalIpv4Subnet> enumerate_local_ipv4_subnets() {
    std::vector<LocalIpv4Subnet> subnets;

    ULONG buf_size = 32768;
    std::vector<std::uint8_t> buffer(buf_size);
    PIP_ADAPTER_ADDRESSES addresses = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data());

    const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG ret = GetAdaptersAddresses(AF_INET, flags, nullptr, addresses, &buf_size);
    if (ret == ERROR_BUFFER_OVERFLOW) {
        buffer.resize(buf_size);
        addresses = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data());
        ret = GetAdaptersAddresses(AF_INET, flags, nullptr, addresses, &buf_size);
    }
    if (ret != NO_ERROR) {
        return subnets;
    }

    for (auto* adapter = addresses; adapter != nullptr; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp ||
            adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK ||
            adapter->IfType == IF_TYPE_TUNNEL) {
            continue;
        }
        const std::string friendly = wide_to_utf8(adapter->FriendlyName);
        for (auto* unicast = adapter->FirstUnicastAddress; unicast != nullptr; unicast = unicast->Next) {
            if (!unicast->Address.lpSockaddr || unicast->Address.lpSockaddr->sa_family != AF_INET) {
                continue;
            }
            const auto* sin = reinterpret_cast<const sockaddr_in*>(unicast->Address.lpSockaddr);
            const std::uint32_t host_ip = ntohl(sin->sin_addr.s_addr);
            if (is_excluded_ipv4(host_ip)) {
                continue;
            }
            const std::uint8_t prefix_len = unicast->OnLinkPrefixLength;
            if (prefix_len == 0 || prefix_len > 32) {
                continue;
            }
            const std::uint32_t mask = (prefix_len == 32)
                                           ? 0xFFFFFFFFU
                                           : (0xFFFFFFFFU << (32U - prefix_len));
            LocalIpv4Subnet s;
            s.address_host_order = host_ip;
            s.mask_host_order = mask;
            s.prefix_length = prefix_len;
            s.interface_name = friendly;
            subnets.push_back(std::move(s));
        }
    }
    return subnets;
}

bool is_ipv4_on_direct_local_subnet(
    std::uint32_t peer_host_order,
    const std::vector<LocalIpv4Subnet>& subnets) {
    const std::uint8_t b1 = static_cast<std::uint8_t>((peer_host_order >> 24) & 0xFFU);
    if (b1 == 127) {
        return true;  // Host loopback only
    }
    for (const auto& s : subnets) {
        if ((peer_host_order & s.mask_host_order) == (s.address_host_order & s.mask_host_order)) {
            return true;
        }
    }
    return false;
}

bool is_ipv4_string_on_direct_local_subnet(
    const std::string& ipv4_str,
    const std::vector<LocalIpv4Subnet>& subnets) {
    in_addr addr = {};
    if (inet_pton(AF_INET, ipv4_str.c_str(), &addr) != 1) {
        return false;
    }
    return is_ipv4_on_direct_local_subnet(ntohl(addr.s_addr), subnets);
}

FirewallRuleStatus query_windows_firewall_rule_status() {
    FirewallRuleStatus status;
    wchar_t sys_dir[MAX_PATH] = {};
    const UINT n = GetSystemDirectoryW(sys_dir, MAX_PATH);
    std::wstring netsh_exe = (n > 0 && n < MAX_PATH)
                                 ? (std::wstring(sys_dir, n) + L"\\netsh.exe")
                                 : L"netsh.exe";

    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
        status.summary = "Không thể khởi tạo pipe kiểm tra tường lửa Windows";
        return status;
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = write_pipe;
    si.hStdError = write_pipe;

    std::wstring cmd =
        L"\"" + netsh_exe + L"\" advfirewall firewall show rule name=\"Clipboard Quick Send (LAN TLS)\"";
    PROCESS_INFORMATION pi = {};
    const BOOL started = CreateProcessW(
        nullptr,
        cmd.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW,
        nullptr,
        nullptr,
        &si,
        &pi);
    CloseHandle(write_pipe);

    if (!started) {
        CloseHandle(read_pipe);
        status.summary = "Không thể chạy netsh kiểm tra Windows Firewall";
        return status;
    }

    WaitForSingleObject(pi.hProcess, 1500);
    std::string output;
    char buf[512] = {};
    DWORD bytes_read = 0;
    while (ReadFile(read_pipe, buf, sizeof(buf), &bytes_read, nullptr) && bytes_read > 0) {
        output.append(buf, bytes_read);
        if (output.size() > 16384) {
            break;
        }
    }
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(read_pipe);

    status.checked = true;
    if (exit_code == 0 && !output.empty()) {
        status.rule_present = true;
        const std::string lower = to_lower_ascii(output);
        status.enabled = (lower.find(": yes") != std::string::npos) ||
                         (lower.find(":yes") != std::string::npos) ||
                         (lower.find(" yes") != std::string::npos);
        status.summary = status.enabled
                             ? "Đã cấu hình quy tắc Windows Firewall (LocalSubnet TCP)"
                             : "Đã tìm thấy quy tắc tường lửa nhưng đang tắt";
    } else {
        status.rule_present = false;
        status.enabled = false;
        status.summary = "Chưa có quy tắc Windows Firewall (LAN TLS)";
    }
    return status;
}

}  // namespace clipqs::discovery
