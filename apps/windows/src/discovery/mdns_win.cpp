#include "discovery/mdns_win.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <windns.h>

#include <condition_variable>
#include <mutex>
#include <string_view>

#ifndef DNS_REQUEST_PENDING
#define DNS_REQUEST_PENDING 9506L
#endif

namespace clipqs::discovery {
namespace {

std::wstring utf8_to_wide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring w(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), w.data(), needed);
    return w;
}

std::wstring get_local_mdns_hostname(std::string_view fallback_host) {
    WCHAR buf[256] = {};
    DWORD len = static_cast<DWORD>(sizeof(buf) / sizeof(buf[0]));
    if (GetComputerNameExW(ComputerNameDnsHostname, buf, &len) && len > 0) {
        std::wstring h(buf, len);
        if (h.find(L'.') == std::wstring::npos) {
            h += L".local";
        }
        return h;
    }
    return utf8_to_wide(fallback_host);
}

std::string sanitize_instance_label(std::string_view server_name, std::string_view server_id) {
    std::string clean;
    clean.reserve(server_name.size());
    for (unsigned char c : server_name) {
        if (c == '.' || c < 0x20 || c == 0x7F) {
            clean.push_back('-');
        } else {
            clean.push_back(static_cast<char>(c));
        }
        if (clean.size() >= 32) {
            break;
        }
    }
    if (clean.empty()) {
        clean = "Windows-PC";
    }
    std::string short_id;
    for (char c : server_id) {
        if (c != '-') {
            short_id.push_back(c);
        }
        if (short_id.size() == 8) {
            break;
        }
    }
    if (short_id.empty()) {
        short_id = "00000000";
    }
    return clean + " (" + short_id + ")._clipqs._tcp.local";
}

}  // namespace

struct MdnsAdvertiser::Impl {
    mutable std::mutex mutex;
    std::condition_variable cv;
    bool registered = false;
    bool done_signal = false;
    DWORD last_status = NO_ERROR;
    std::string instance_name;
    std::wstring w_instance_name;
    std::wstring w_host_name;
    PDNS_SERVICE_INSTANCE service_instance = nullptr;
    DNS_SERVICE_CANCEL cancel_handle = {};
    IP4_ADDRESS ip4_addr = 0;

    static VOID WINAPI on_register_complete(
        DWORD status,
        PVOID query_context,
        PDNS_SERVICE_INSTANCE instance) {
        auto* self = static_cast<Impl*>(query_context);
        if (!self) {
            if (instance) {
                DnsServiceFreeInstance(instance);
            }
            return;
        }
        {
            std::lock_guard<std::mutex> lock(self->mutex);
            self->last_status = status;
            if (status == NO_ERROR) {
                self->registered = true;
            }
            self->done_signal = true;
        }
        if (instance) {
            DnsServiceFreeInstance(instance);
        }
        self->cv.notify_all();
    }

    static VOID WINAPI on_deregister_complete(
        DWORD status,
        PVOID query_context,
        PDNS_SERVICE_INSTANCE instance) {
        auto* self = static_cast<Impl*>(query_context);
        if (instance) {
            DnsServiceFreeInstance(instance);
        }
        if (!self) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(self->mutex);
            (void)status;
            self->registered = false;
            self->done_signal = true;
        }
        self->cv.notify_all();
    }
};

MdnsAdvertiser::MdnsAdvertiser() : impl_(std::make_unique<Impl>()) {}

MdnsAdvertiser::~MdnsAdvertiser() {
    stop();
}

bool MdnsAdvertiser::start(const MdnsServiceInfo& info, std::string& out_error) {
    stop();

    if (info.server_id.empty() || info.server_host.empty() || info.port == 0) {
        out_error = "Invalid MdnsServiceInfo";
        return false;
    }

    const std::string inst = sanitize_instance_label(info.server_name, info.server_id);
    const std::wstring w_inst = utf8_to_wide(inst);
    // SRV target must use the machine's OS .local hostname so Windows Dnscache answers A/AAAA queries;
    // the synthetic TLS SAN hostname stays in TXT host= for pinned verification.
    const std::wstring w_srv_host = get_local_mdns_hostname(info.server_host);

    const std::wstring w_v = L"1";
    const std::wstring w_id = utf8_to_wide(info.server_id);
    const std::wstring w_txt_host = utf8_to_wide(info.server_host);
    const std::wstring w_fp = utf8_to_wide(info.cert_sha256_prefix.substr(0, 16));

    const PCWSTR keys[] = {L"v", L"id", L"host", L"fp"};
    const PCWSTR values[] = {w_v.c_str(), w_id.c_str(), w_txt_host.c_str(), w_fp.c_str()};

    PIP4_ADDRESS pip4 = nullptr;
    if (!info.primary_ipv4.empty()) {
        struct in_addr addr4 = {};
        if (inet_pton(AF_INET, info.primary_ipv4.c_str(), &addr4) == 1) {
            impl_->ip4_addr = static_cast<IP4_ADDRESS>(addr4.s_addr);
            pip4 = &impl_->ip4_addr;
        }
    }

    PDNS_SERVICE_INSTANCE instance = DnsServiceConstructInstance(
        w_inst.c_str(),
        w_srv_host.c_str(),
        pip4,
        nullptr,
        info.port,
        0,
        0,
        4,
        const_cast<PCWSTR*>(keys),
        const_cast<PCWSTR*>(values));
    if (!instance) {
        out_error = "DnsServiceConstructInstance returned null";
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->instance_name = inst;
        impl_->w_instance_name = w_inst;
        impl_->w_host_name = w_srv_host;
        impl_->service_instance = instance;
        impl_->done_signal = false;
        impl_->registered = false;
        impl_->last_status = NO_ERROR;
    }

    DNS_SERVICE_REGISTER_REQUEST req = {};
    req.Version = DNS_QUERY_REQUEST_VERSION1;
    req.InterfaceIndex = 0;  // All interfaces
    req.pServiceInstance = instance;
    req.pRegisterCompletionCallback = &Impl::on_register_complete;
    req.pQueryContext = impl_.get();
    req.hCredentials = nullptr;
    req.unicastEnabled = FALSE;

    const DWORD ret = DnsServiceRegister(&req, &impl_->cancel_handle);
    if (ret != DNS_REQUEST_PENDING && ret != NO_ERROR) {
        DnsServiceFreeInstance(instance);
        impl_->service_instance = nullptr;
        out_error = "DnsServiceRegister failed with Win32 status " + std::to_string(ret);
        return false;
    }

    if (ret == DNS_REQUEST_PENDING) {
        std::unique_lock<std::mutex> lock(impl_->mutex);
        impl_->cv.wait_for(lock, std::chrono::milliseconds(1500), [&] {
            return impl_->done_signal;
        });
        if (impl_->done_signal && impl_->last_status != NO_ERROR) {
            out_error = "DnsServiceRegister callback failed with status " + std::to_string(impl_->last_status);
            return false;
        }
    } else {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->registered = true;
    }
    return true;
}

void MdnsAdvertiser::stop() {
    PDNS_SERVICE_INSTANCE inst = nullptr;
    bool was_registered = false;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        inst = impl_->service_instance;
        was_registered = impl_->registered;
        impl_->done_signal = false;
    }
    if (!inst) {
        return;
    }

    if (was_registered) {
        DNS_SERVICE_REGISTER_REQUEST req = {};
        req.Version = DNS_QUERY_REQUEST_VERSION1;
        req.InterfaceIndex = 0;
        req.pServiceInstance = inst;
        req.pRegisterCompletionCallback = &Impl::on_deregister_complete;
        req.pQueryContext = impl_.get();

        DNS_SERVICE_CANCEL cancel = {};
        const DWORD ret = DnsServiceDeRegister(&req, &cancel);
        if (ret == DNS_REQUEST_PENDING) {
            std::unique_lock<std::mutex> lock(impl_->mutex);
            impl_->cv.wait_for(lock, std::chrono::milliseconds(1000), [&] {
                return impl_->done_signal;
            });
        }
    } else {
        DnsServiceRegisterCancel(&impl_->cancel_handle);
    }

    DnsServiceFreeInstance(inst);
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->service_instance = nullptr;
    impl_->registered = false;
}

bool MdnsAdvertiser::is_registered() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->registered;
}

std::string MdnsAdvertiser::registered_instance_name() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->instance_name;
}

}  // namespace clipqs::discovery
