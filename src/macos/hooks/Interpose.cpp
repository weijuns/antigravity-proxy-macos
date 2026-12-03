// DYLD interposition hooks for macOS.
//
// macOS has no DLL search-order hijacking. The launcher injects this dylib
// with DYLD_INSERT_LIBRARIES; the hooks below then redirect only the target
// application's TCP traffic to the configured SOCKS5/HTTP proxy.
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/Config.hpp"
#include "core/Logger.hpp"
#include "core/NetUtil.hpp"
#include "core/Paths.hpp"
#include "network/FakeIP.hpp"
#include "network/ProxyClient.hpp"

extern "C" char** environ;

namespace agp::hooks {

// Constant-initialized (no dynamic initializer) so it is safe to read even
// while libSystem/malloc are still initializing. Interposed functions such as
// close() are called during that phase; before we are ready they must take a
// direct, allocation-free path to the original function.
bool g_hooks_ready = false;

struct SocketTarget {
    std::string host;
    uint16_t port = 0;
    bool proxied = false;
    bool is_ipv6 = false;
    uint64_t created_ms = 0;
    uint64_t sent_bytes = 0;
    uint64_t recv_bytes = 0;
};

struct Runtime {
    std::atomic<bool> available {false};
    std::atomic<bool> network_hooks {false};
    std::atomic<bool> ready {false};
    std::string process_name;
    std::mutex mutex;
    std::unordered_map<int, SocketTarget> targets;
    std::atomic<bool> logged_udp_proxy_unsupported {false};
    std::atomic<bool> logged_route_direct {false};
};

inline Runtime& State() {
    static Runtime state;
    return state;
}

inline uint64_t NowMs() {
    struct timespec ts {};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000u + static_cast<uint64_t>(ts.tv_nsec / 1000000);
}

inline void RememberTarget(int fd, const SocketTarget& target) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().targets[fd] = target;
}

inline void ForgetTarget(int fd) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().targets.erase(fd);
}

inline bool CopyTarget(int from, int to) {
    std::lock_guard<std::mutex> lock(State().mutex);
    auto it = State().targets.find(from);
    if (it == State().targets.end()) return false;
    State().targets[to] = it->second;
    return true;
}

inline void AccountBytes(int fd, bool sent, size_t bytes) {
    if (!Config::Instance().trafficLogging) return;
    std::lock_guard<std::mutex> lock(State().mutex);
    auto it = State().targets.find(fd);
    if (it == State().targets.end()) return;
    if (sent) it->second.sent_bytes += bytes;
    else it->second.recv_bytes += bytes;
}

// --------------------------------------------------------------------------
// Configuration / runtime setup
// --------------------------------------------------------------------------

inline std::string BuildNoProxyValue(const Config& config) {
    std::string value = "127.0.0.1,localhost,::1,*.local,.local";
    const std::string proxy_host = NormalizeHost(config.proxy.host);
    if (!proxy_host.empty() && !IsIpLiteralHost(proxy_host)) {
        value += "," + proxy_host;
    }

    if (config.rules.routing.use_default_private) {
        value += ",10.0.0.0/8,172.16.0.0/12,192.168.0.0/16,169.254.0.0/16,fc00::/7,fe80::/10";
    }

    for (const auto& rule : config.rules.routing.rules) {
        if (!rule.enabled || ToLowerAscii(rule.action) != "direct") continue;
        for (const auto& domain : rule.domains) {
            std::string d = ToLowerAscii(domain);
            if (d.empty()) continue;
            if (d.rfind("*.", 0) == 0) d = d.substr(1);  // Go NO_PROXY: ".example.com"
            value += "," + d;
        }
        for (const auto& cidr : rule.ip_cidrs_v4) value += "," + cidr;
        for (const auto& cidr : rule.ip_cidrs_v6) value += "," + cidr;
    }
    return value;
}

inline void ExportProxyEnvironment(const Config& config) {
    const std::string url = config.ProxyUrl();
    ::setenv("HTTPS_PROXY", url.c_str(), 1);
    ::setenv("HTTP_PROXY", url.c_str(), 1);
    ::setenv("ALL_PROXY", url.c_str(), 1);
    ::setenv("https_proxy", url.c_str(), 1);
    ::setenv("http_proxy", url.c_str(), 1);
    ::setenv("all_proxy", url.c_str(), 1);
    const std::string no_proxy = BuildNoProxyValue(config);
    ::setenv("NO_PROXY", no_proxy.c_str(), 1);
    ::setenv("no_proxy", no_proxy.c_str(), 1);
    ::setenv("AGP_CONFIG_PATH", config.resolvedPath().c_str(), 1);
}

inline bool ShouldEnableForProcess(const std::string& process_name, const Config& config) {
    const std::string lower = ToLowerAscii(process_name);

    // The launcher injects the main Electron process unconditionally. Helpers
    // inherit the dylib; apply target_processes to them (matching upstream,
    // where target_processes only gates child-process injection).
    if (lower == "antigravity" || lower.rfind("antigravity", 0) == 0) return true;
    if (config.targetProcesses.empty()) return true;
    return config.ShouldInject(process_name);
}

void Initialize() {
    if (State().ready.exchange(true)) return;

    Logger::Initialize();
    Logger::Info("Antigravity-Proxy dylib loaded (macOS build), pid=" + std::to_string(getpid()) +
                 ", process=" + ProcessName());

    Config& config = Config::Instance();
    if (!config.Load()) {
        Logger::Error("Config load failed; entering BYPASS mode (hooks are not installed).");
        State().available.store(false);
        State().network_hooks.store(false);
        return;
    }

    State().process_name = ProcessName();
    if (!ShouldEnableForProcess(State().process_name, config)) {
        Logger::Info("Process '" + State().process_name +
                     "' is not in target_processes; hooks disabled for this process.");
        State().available.store(false);
        State().network_hooks.store(false);
        return;
    }

    ExportProxyEnvironment(config);

    if (config.fakeIp.enabled) {
        (void)FakeIP::Instance();  // lazy init + log
    }

    State().available.store(true);
    State().network_hooks.store(true);
    __atomic_store_n(&g_hooks_ready, true, __ATOMIC_RELEASE);
    Logger::Info("Network hooks active: process=" + State().process_name + 
                 ", proxy=" + config.ProxyUrl() +
                 ", fake_ip=" + (config.fakeIp.enabled ? "on" : "off"));
}

inline bool Enabled() {
    return State().available.load(std::memory_order_relaxed) &&
           State().network_hooks.load(std::memory_order_relaxed);
}

// --------------------------------------------------------------------------
// Routing / policy
// --------------------------------------------------------------------------

struct Target {
    std::string host;       // domain (recovered from FakeIP) or IP literal
    std::string ip;         // IP literal
    uint16_t port = 0;
    bool is_ipv6 = false;
    bool was_fake_ip = false;
    bool family_ok = false;
};

inline bool ExtractTarget(const sockaddr* address, socklen_t length, Target* target) {
    if (address == nullptr || target == nullptr) return false;
    *target = Target {};

    if (address->sa_family == AF_INET) {
        if (length < sizeof(sockaddr_in)) return false;
        const auto* v4 = reinterpret_cast<const sockaddr_in*>(address);
        char buffer[INET_ADDRSTRLEN] = {0};
        if (::inet_ntop(AF_INET, &v4->sin_addr, buffer, sizeof(buffer)) == nullptr) return false;
        target->ip = buffer;
        target->host = buffer;
        target->port = ntohs(v4->sin_port);
        target->family_ok = true;
        return true;
    }
    if (address->sa_family == AF_INET6) {
        if (length < sizeof(sockaddr_in6)) return false;
        const auto* v6 = reinterpret_cast<const sockaddr_in6*>(address);
        if (IN6_IS_ADDR_V4MAPPED(&v6->sin6_addr)) {
            in_addr v4 {};
            std::memcpy(&v4, reinterpret_cast<const unsigned char*>(&v6->sin6_addr) + 12, sizeof(v4));
            char buffer[INET_ADDRSTRLEN] = {0};
            if (::inet_ntop(AF_INET, &v4, buffer, sizeof(buffer)) == nullptr) return false;
            target->ip = buffer;
            target->host = buffer;
            target->port = ntohs(v6->sin6_port);
            target->family_ok = true;
            return true;
        }
        char buffer[INET6_ADDRSTRLEN] = {0};
        if (::inet_ntop(AF_INET6, &v6->sin6_addr, buffer, sizeof(buffer)) == nullptr) return false;
        target->ip = buffer;
        target->host = buffer;
        target->port = ntohs(v6->sin6_port);
        target->is_ipv6 = true;
        target->family_ok = true;
        return true;
    }
    return false;
}

inline bool IsProxySelf(const std::string& host, uint16_t port, const ProxyConfig& proxy) {
    if (port != static_cast<uint16_t>(proxy.port)) return false;
    const std::string normalized = NormalizeHost(host);
    const std::string proxy_host = NormalizeHost(proxy.host);
    if (normalized == proxy_host) return true;
    // 127.0.0.1/localhost equivalence when the proxy is bound to loopback.
    if (IsLoopbackHost(normalized) && IsLoopbackHost(proxy_host)) return true;
    return false;
}

// FakeIPs only make sense while a proxy is configured: connect() does not
// rewrite them when proxy.port is 0, so allocating one would send the app to a
// dead 198.18.x.x address (upstream v2.6 ShouldAllocFakeIp).
inline bool ShouldAllocFakeIp(const Config& config) {
    return config.fakeIp.enabled && config.proxy.port != 0;
}

inline std::string EffectiveUdpAction(const Config& config) {    const std::string& mode = config.rules.udp_mode;
    if (mode == "direct") return "direct";
    if (mode == "proxy") return "proxy";
    if (mode == "auto") {
        if (config.proxy.type == "socks5") return "proxy";
        return config.rules.udp_fallback == "direct" ? "direct" : "block";
    }
    return "block";
}

// Exemptions when the effective UDP policy is "block" (upstream v2.6.5, issue
// #169): loopback, UDP/53, and destinations that a `direct` routing rule
// matches (including the built-in default-private LAN ranges). A `block`
// policy should only stop UDP from leaking to the public internet, not break
// LAN P2P such as WebRTC host candidates.
//
// Only an explicit rule hit with action=direct is exempted; default_action is
// deliberately ignored so `default_action=direct` cannot disable blocking.
inline bool IsUdpBlockExempt(const Config& config, const sockaddr* address, socklen_t length,
                             const std::string& ip, uint16_t port, bool is_ipv6) {
    if (address == nullptr) return false;
    if (IsLoopbackSockaddr(address, length)) return true;
    if (port == 53) return true;
    if (ip.empty()) return false;
    std::string action;
    return config.rules.MatchRouting("", ip, is_ipv6, port, "udp", &action, nullptr) &&
           action == "direct";
}

inline int GetSocketType(int fd) {
    int type = 0;
    socklen_t length = sizeof(type);
    if (::getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &length) != 0) return -1;
    return type;
}

// Resolve the real address for a direct connection whose original sockaddr is
// a FakeIP. Returns the selected sockaddr in `out` when successful.
inline bool ResolveDirectAddress(const Target& target, int app_family, sockaddr_storage* out,
                                 socklen_t* out_length) {
    if (target.host.empty() || IsIpLiteralHost(target.host)) return false;
    addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* result = nullptr;
    const std::string service = std::to_string(target.port);
    if (::getaddrinfo(target.host.c_str(), service.c_str(), &hints, &result) != 0 || result == nullptr) {
        return false;
    }

    bool found = false;
    for (addrinfo* it = result; it != nullptr; it = it->ai_next) {
        const bool family_match = (app_family == AF_INET && it->ai_family == AF_INET) ||
                                  (app_family == AF_INET6 && it->ai_family == AF_INET6);
        if (!family_match) continue;
        std::memcpy(out, it->ai_addr, it->ai_addrlen);
        *out_length = static_cast<socklen_t>(it->ai_addrlen);
        found = true;
        break;
    }
    ::freeaddrinfo(result);
    return found;
}

// --------------------------------------------------------------------------
// Process spawning: propagate DYLD_INSERT_LIBRARIES + proxy environment
// --------------------------------------------------------------------------

inline std::vector<std::string> BuildChildEnvironment(char* const envp[]) {
    std::vector<std::string> environment;
    if (envp != nullptr) {
        for (char* const* item = envp; *item != nullptr; ++item) environment.emplace_back(*item);
    } else {
        for (char* const* item = environ; item != nullptr && *item != nullptr; ++item) {
            environment.emplace_back(*item);
        }
    }

    const Config& config = Config::Instance();
    const bool inject = config.childInjection;
    const std::string dylib = agp::DylibPath();
    const std::string proxy_url = config.ProxyUrl();
    const std::string no_proxy = BuildNoProxyValue(config);

    auto set_or_replace = [&](const std::string& key, const std::string& value) {
        const std::string prefix = key + "=";
        for (auto& entry : environment) {
            if (entry.rfind(prefix, 0) == 0) {
                entry = prefix + value;
                return;
            }
        }
        environment.push_back(prefix + value);
    };

    if (inject && agp::FileExists(dylib)) {
        set_or_replace("DYLD_INSERT_LIBRARIES", dylib);
    }
    set_or_replace("HTTPS_PROXY", proxy_url);
    set_or_replace("HTTP_PROXY", proxy_url);
    set_or_replace("ALL_PROXY", proxy_url);
    set_or_replace("https_proxy", proxy_url);
    set_or_replace("http_proxy", proxy_url);
    set_or_replace("all_proxy", proxy_url);
    set_or_replace("NO_PROXY", no_proxy);
    set_or_replace("no_proxy", no_proxy);
    set_or_replace("AGP_CONFIG_PATH", config.resolvedPath());
    return environment;
}

inline std::vector<char*> ToCharPointers(std::vector<std::string>& environment) {
    std::vector<char*> pointers;
    pointers.reserve(environment.size() + 1);
    for (auto& item : environment) pointers.push_back(item.data());
    pointers.push_back(nullptr);
    return pointers;
}

using SpawnFn = int (*)(pid_t*, const char*, const posix_spawn_file_actions_t*,
                        const posix_spawnattr_t*, char* const[], char* const[]);

inline int SpawnWithEnvironment(SpawnFn spawn_fn, pid_t* pid, const char* path,
                                const posix_spawn_file_actions_t* file_actions,
                                const posix_spawnattr_t* attr, char* const argv[], char* const envp[]) {
    if (spawn_fn == nullptr) return ENOSYS;
    if (!__atomic_load_n(&g_hooks_ready, __ATOMIC_RELAXED)) {
        return spawn_fn(pid, path, file_actions, attr, argv, envp);
    }
    if (!Enabled() || !Config::Instance().childInjection) {
        return spawn_fn(pid, path, file_actions, attr, argv, envp);
    }
    std::vector<std::string> environment = BuildChildEnvironment(envp);
    std::vector<char*> pointers = ToCharPointers(environment);
    return spawn_fn(pid, path, file_actions, attr, argv, pointers.data());
}

// --------------------------------------------------------------------------
// Hook implementations
// --------------------------------------------------------------------------

int HookConnect(int fd, const sockaddr* address, socklen_t length) {
    if (!__atomic_load_n(&g_hooks_ready, __ATOMIC_RELAXED)) {
        return ::connect(fd, address, length);
    }
    if (!Enabled() || address == nullptr) {
        return ::connect(fd, address, length);
    }

    const Config& config = Config::Instance();
    if (config.proxy.port == 0) return ::connect(fd, address, length);

    if (IsLoopbackSockaddr(address, length)) {
        ForgetTarget(fd);
        return ::connect(fd, address, length);
    }

    const int socket_type = GetSocketType(fd);
    if (socket_type == SOCK_DGRAM) {
        const std::string action = EffectiveUdpAction(config);
        if (action == "direct") return ::connect(fd, address, length);

        // Either "block" or the not-yet-supported "proxy" mode. Always allow
        // loopback, DNS (53) and destinations matched by a direct routing rule
        // (LAN/private ranges) so UDP P2P keeps working.
        std::string udp_host;
        uint16_t udp_port = 0;
        bool udp_is6 = false;
        const bool got_udp_target =
            SockaddrToHostPort(address, length, &udp_host, &udp_port, &udp_is6);
        if (IsUdpBlockExempt(config, address, length, udp_host, udp_port,
                             got_udp_target && udp_is6)) {
            return ::connect(fd, address, length);
        }
        if (action == "proxy" && !State().logged_udp_proxy_unsupported.exchange(true)) {
            Logger::Warn("udp_mode=proxy is not implemented in this macOS build; "
                         "UDP is blocked to avoid leaks. Set udp_mode=direct to allow it.");
        } else if (action == "block" && !State().logged_udp_proxy_unsupported.exchange(true)) {
            Logger::Warn("UDP connect blocked (udp_mode=" + config.rules.udp_mode + ")");
        }
        errno = EACCES;
        return -1;
    }
    if (socket_type != SOCK_STREAM) {
        return ::connect(fd, address, length);
    }

    Target target;
    if (!ExtractTarget(address, length, &target)) {
        return ::connect(fd, address, length);
    }

    if (config.fakeIp.enabled && !target.is_ipv6) {
        uint32_t ip_network = 0;
        if (address->sa_family == AF_INET) {
            ip_network = reinterpret_cast<const sockaddr_in*>(address)->sin_addr.s_addr;
        } else {
            in_addr v4 {};
            std::memcpy(&v4, reinterpret_cast<const unsigned char*>(
                                 &reinterpret_cast<const sockaddr_in6*>(address)->sin6_addr) + 12,
                        sizeof(v4));
            ip_network = v4.s_addr;
        }
        if (FakeIP::Instance().IsFakeIp(ip_network)) {
            const std::string domain = FakeIP::Instance().Lookup(ip_network);
            if (!domain.empty()) {
                target.host = domain;
                target.was_fake_ip = true;
            }
        }
    }

    // Never proxy a connection to the proxy itself (prevents loops).
    if (IsProxySelf(target.host, target.port, config.proxy)) {
        return ::connect(fd, address, length);
    }

    // Pure IPv6 semantics are decided before routing rules.
    if (target.is_ipv6) {
        if (config.rules.ipv6_mode == "direct") {
            return ::connect(fd, address, length);
        }
        if (config.rules.ipv6_mode == "block") {
            Logger::Warn("IPv6 connect blocked (ipv6_mode=block): " +
                         EndpointKey(target.ip, target.port, true));
            errno = EAFNOSUPPORT;
            return -1;
        }
    }

    std::string route_action;
    std::string route_rule;
    config.rules.MatchRouting(target.host, target.ip, target.is_ipv6, target.port, "tcp",
                              &route_action, &route_rule);
    if (route_action == "direct") {
        if (!State().logged_route_direct.exchange(true) || Logger::IsEnabled(LogLevel::Debug)) {
            Logger::Info("[Route] direct rule=" + (route_rule.empty() ? std::string("(default)") : route_rule) +
                         ", target=" + EndpointKey(target.host, target.port, target.is_ipv6));
        }
        if (target.was_fake_ip) {
            sockaddr_storage resolved {};
            socklen_t resolved_length = 0;
            if (ResolveDirectAddress(target, reinterpret_cast<const sockaddr*>(address)->sa_family,
                                     &resolved, &resolved_length)) {
                return ::connect(fd, reinterpret_cast<sockaddr*>(&resolved), resolved_length);
            }
            Logger::Warn("[Route] direct target was a FakeIP and re-resolution failed; " +
                         target.host + " may be unreachable");
        }
        return ::connect(fd, address, length);
    }

    if (target.port == 53 && config.rules.dns_mode == "direct") {
        return ::connect(fd, address, length);
    }
    if (!config.rules.IsPortAllowed(target.port)) {
        if (Logger::IsEnabled(LogLevel::Debug)) {
            Logger::Debug("Port " + std::to_string(target.port) + " not in allowed_ports; direct");
        }
        return ::connect(fd, address, length);
    }

    // Connect the application's own fd to the proxy, then perform the tunnel
    // handshake. This keeps the fd identity (and poll/select semantics) intact.
    int connect_error = 0;
    const int app_family = reinterpret_cast<const sockaddr*>(address)->sa_family;
    if (!proxy::ConnectFdToProxy(fd, config.proxy, app_family, config.timeout.connect_ms, &connect_error)) {
        Logger::Error("Failed to connect to proxy " + config.proxy.host + ":" +
                      std::to_string(config.proxy.port) + ": " + std::strerror(connect_error));
        errno = connect_error;
        return -1;
    }

    if (!proxy::Handshake(fd, target.host, target.port)) {
        Logger::Error("Proxy handshake failed for " + EndpointKey(target.host, target.port, target.is_ipv6));
        errno = ECONNREFUSED;
        return -1;
    }

    SocketTarget record;
    record.host = target.host;
    record.port = target.port;
    record.proxied = true;
    record.is_ipv6 = target.is_ipv6;
    record.created_ms = NowMs();
    RememberTarget(fd, record);

    if (Logger::IsEnabled(LogLevel::Info)) {
        Logger::Info("Proxied " + EndpointKey(target.host, target.port, target.is_ipv6) +
                     " via " + config.ProxyUrl() + " (fd=" + std::to_string(fd) + ")");
    }
    return 0;
}

int HookGetaddrinfo(const char* node, const char* service, const addrinfo* hints, addrinfo** result) {
    if (!__atomic_load_n(&g_hooks_ready, __ATOMIC_RELAXED)) {
        return ::getaddrinfo(node, service, hints, result);
    }
    if (!Enabled() || node == nullptr || result == nullptr) {
        return ::getaddrinfo(node, service, hints, result);
    }

    const Config& config = Config::Instance();
    if (!ShouldAllocFakeIp(config)) {
        return ::getaddrinfo(node, service, hints, result);
    }

    const std::string host(node);
    if (host.empty() || IsLoopbackHost(host) || IsIpLiteralHost(host)) {
        return ::getaddrinfo(node, service, hints, result);
    }
    // Skip macOS service-discovery names and DNS-SD domains.
    const std::string lower = ToLowerAscii(host);
    if (lower.find('.') == std::string::npos ||
        (lower.size() >= 6 && lower.compare(lower.size() - 6, 6, ".local") == 0)) {
        return ::getaddrinfo(node, service, hints, result);
    }
    if (lower.size() >= 6 && lower.compare(lower.size() - 6, 6, ".arpa") == 0) {
        return ::getaddrinfo(node, service, hints, result);
    }

    const int family = hints != nullptr ? hints->ai_family : AF_UNSPEC;
    if (family != AF_UNSPEC && family != AF_INET && family != AF_INET6) {
        return ::getaddrinfo(node, service, hints, result);
    }
    if (hints != nullptr && (hints->ai_flags & AI_NUMERICHOST) != 0) {
        return ::getaddrinfo(node, service, hints, result);
    }

    // Do not synthesize FakeIP for domains that routing sends direct.
    std::string route_action;
    std::string route_rule;
    config.rules.MatchRouting(host, "", false, 0, "tcp", &route_action, &route_rule);
    if (route_action == "direct") {
        if (Logger::IsEnabled(LogLevel::Debug)) {
            Logger::Debug("[Route] DNS bypass FakeIP rule=" +
                          (route_rule.empty() ? std::string("(default)") : route_rule) + ", host=" + host);
        }
        return ::getaddrinfo(node, service, hints, result);
    }

    const uint32_t fake = FakeIP::Instance().Alloc(host);
    if (fake == 0) return ::getaddrinfo(node, service, hints, result);

    std::string fake_node = FakeIP::IpToString(fake);
    if (family == AF_INET6) fake_node = "::ffff:" + fake_node;

    int rc = ::getaddrinfo(fake_node.c_str(), service, hints, result);
    if (rc == 0) {
        if (Logger::IsEnabled(LogLevel::Debug)) {
            Logger::Debug("FakeIP: " + host + " -> " + FakeIP::IpToString(fake));
        }
        return 0;
    }
    Logger::Warn("FakeIP synthetic getaddrinfo failed (" + std::to_string(rc) +
                 "), falling back to real DNS for " + host);
    return ::getaddrinfo(node, service, hints, result);
}

struct hostent* HookGethostbyname(const char* name) {
    if (!__atomic_load_n(&g_hooks_ready, __ATOMIC_RELAXED)) return ::gethostbyname(name);
    if (!Enabled() || name == nullptr) return ::gethostbyname(name);
    const Config& config = Config::Instance();
    if (!ShouldAllocFakeIp(config)) return ::gethostbyname(name);

    const std::string host(name);
    if (host.empty() || IsLoopbackHost(host) || IsIpLiteralHost(host) ||
        host.find('.') == std::string::npos) {
        return ::gethostbyname(name);
    }
    std::string route_action;
    std::string route_rule;
    config.rules.MatchRouting(host, "", false, 0, "tcp", &route_action, &route_rule);
    if (route_action == "direct") return ::gethostbyname(name);

    const uint32_t fake = FakeIP::Instance().Alloc(host);
    if (fake == 0) return ::gethostbyname(name);
    return ::gethostbyname(FakeIP::IpToString(fake).c_str());
}

struct hostent* HookGethostbyname2(const char* name, int family) {
    if (!__atomic_load_n(&g_hooks_ready, __ATOMIC_RELAXED)) return ::gethostbyname2(name, family);
    if (!Enabled() || name == nullptr || (family != AF_INET && family != AF_INET6)) {
        return ::gethostbyname2(name, family);
    }
    const Config& config = Config::Instance();
    if (!ShouldAllocFakeIp(config)) return ::gethostbyname2(name, family);

    const std::string host(name);
    if (host.empty() || IsLoopbackHost(host) || IsIpLiteralHost(host) ||
        host.find('.') == std::string::npos) {
        return ::gethostbyname2(name, family);
    }
    std::string route_action;
    std::string route_rule;
    config.rules.MatchRouting(host, "", false, 0, "tcp", &route_action, &route_rule);
    if (route_action == "direct") return ::gethostbyname2(name, family);

    const uint32_t fake = FakeIP::Instance().Alloc(host);
    if (fake == 0) return ::gethostbyname2(name, family);
    std::string fake_node = FakeIP::IpToString(fake);
    if (family == AF_INET6) fake_node = "::ffff:" + fake_node;
    return ::gethostbyname2(fake_node.c_str(), family);
}

int HookClose(int fd) {
    if (!__atomic_load_n(&g_hooks_ready, __ATOMIC_RELAXED)) return ::close(fd);
    if (State().available.load(std::memory_order_relaxed)) {
        ForgetTarget(fd);
    }
    return ::close(fd);
}

int HookDup(int fd) {
    if (!__atomic_load_n(&g_hooks_ready, __ATOMIC_RELAXED)) return ::dup(fd);
    const int result = ::dup(fd);
    if (result >= 0 && State().available.load(std::memory_order_relaxed)) {
        CopyTarget(fd, result);
    }
    return result;
}

int HookDup2(int from, int to) {
    if (!__atomic_load_n(&g_hooks_ready, __ATOMIC_RELAXED)) return ::dup2(from, to);
    const int result = ::dup2(from, to);
    if (result >= 0 && State().available.load(std::memory_order_relaxed)) {
        ForgetTarget(to);
        CopyTarget(from, to);
    }
    return result;
}

ssize_t HookSend(int fd, const void* buffer, size_t length, int flags) {
    if (!__atomic_load_n(&g_hooks_ready, __ATOMIC_RELAXED)) return ::send(fd, buffer, length, flags);
    const ssize_t result = ::send(fd, buffer, length, flags);
    if (result > 0) AccountBytes(fd, true, static_cast<size_t>(result));
    return result;
}

ssize_t HookRecv(int fd, void* buffer, size_t length, int flags) {
    if (!__atomic_load_n(&g_hooks_ready, __ATOMIC_RELAXED)) return ::recv(fd, buffer, length, flags);
    const ssize_t result = ::recv(fd, buffer, length, flags);
    if (result > 0) AccountBytes(fd, false, static_cast<size_t>(result));
    return result;
}

// UDP: enforce block/direct policy for sendto/recvfrom when the socket was not
// connected through HookConnect. Proxy mode is deliberately blocked in this
// build (see HookConnect) to avoid accidental direct leakage.
ssize_t HookSendto(int fd, const void* buffer, size_t length, int flags,
                   const sockaddr* destination, socklen_t destination_length) {
    if (!__atomic_load_n(&g_hooks_ready, __ATOMIC_RELAXED)) {
        return ::sendto(fd, buffer, length, flags, destination, destination_length);
    }
    if (!Enabled() || destination == nullptr) {
        return ::sendto(fd, buffer, length, flags, destination, destination_length);
    }
    const Config& config = Config::Instance();
    const std::string action = EffectiveUdpAction(config);
    if (action == "block" || action == "proxy") {
        std::string host;
        uint16_t port = 0;
        bool is6 = false;
        const bool allowed = !SockaddrToHostPort(destination, destination_length, &host, &port, &is6) ||
                             port == 53 || IsLoopbackSockaddr(destination, destination_length);
        if (!allowed) {
            errno = EACCES;
            return -1;
        }
    }
    const ssize_t result = ::sendto(fd, buffer, length, flags, destination, destination_length);
    if (result > 0) AccountBytes(fd, true, static_cast<size_t>(result));
    return result;
}

ssize_t HookRecvfrom(int fd, void* buffer, size_t length, int flags,
                     sockaddr* source, socklen_t* source_length) {
    if (!__atomic_load_n(&g_hooks_ready, __ATOMIC_RELAXED)) {
        return ::recvfrom(fd, buffer, length, flags, source, source_length);
    }
    const ssize_t result = ::recvfrom(fd, buffer, length, flags, source, source_length);
    if (result > 0) AccountBytes(fd, false, static_cast<size_t>(result));
    return result;
}

int HookPosixSpawn(pid_t* pid, const char* path, const posix_spawn_file_actions_t* file_actions,
                   const posix_spawnattr_t* attr, char* const argv[], char* const envp[]) {
    if (!__atomic_load_n(&g_hooks_ready, __ATOMIC_RELAXED)) {
        return ::posix_spawn(pid, path, file_actions, attr, argv, envp);
    }
    Logger::Debug("posix_spawn: " + std::string(path != nullptr ? path : "(null)"));
    return SpawnWithEnvironment(::posix_spawn, pid, path, file_actions, attr, argv, envp);
}

int HookPosixSpawnp(pid_t* pid, const char* path, const posix_spawn_file_actions_t* file_actions,
                    const posix_spawnattr_t* attr, char* const argv[], char* const envp[]) {
    if (!__atomic_load_n(&g_hooks_ready, __ATOMIC_RELAXED)) {
        return ::posix_spawnp(pid, path, file_actions, attr, argv, envp);
    }
    Logger::Debug("posix_spawnp: " + std::string(path != nullptr ? path : "(null)"));
    return SpawnWithEnvironment(::posix_spawnp, pid, path, file_actions, attr, argv, envp);
}

int HookExecve(const char* path, char* const argv[], char* const envp[]) {
    if (!__atomic_load_n(&g_hooks_ready, __ATOMIC_RELAXED)) return ::execve(path, argv, envp);
    if (!Enabled() || !Config::Instance().childInjection) {
        return ::execve(path, argv, envp);
    }
    std::vector<std::string> environment = BuildChildEnvironment(envp);
    std::vector<char*> pointers = ToCharPointers(environment);
    return ::execve(path, argv, pointers.data());
}

}  // namespace agp::hooks

// --------------------------------------------------------------------------
// DYLD interposition table
// --------------------------------------------------------------------------

#define AGP_INTERPOSE(repl, target)                                                            \
    __attribute__((used)) static struct {                                                      \
        const void* replacement;                                                               \
        const void* replacee;                                                                  \
    } _agp_interpose_##target __attribute__((section("__DATA,__interpose"))) = {               \
        reinterpret_cast<const void*>(&repl),                                                   \
        reinterpret_cast<const void*>(&target)}

AGP_INTERPOSE(agp::hooks::HookConnect, connect);
AGP_INTERPOSE(agp::hooks::HookGetaddrinfo, getaddrinfo);
AGP_INTERPOSE(agp::hooks::HookGethostbyname, gethostbyname);
AGP_INTERPOSE(agp::hooks::HookGethostbyname2, gethostbyname2);
AGP_INTERPOSE(agp::hooks::HookClose, close);
AGP_INTERPOSE(agp::hooks::HookDup, dup);
AGP_INTERPOSE(agp::hooks::HookDup2, dup2);
AGP_INTERPOSE(agp::hooks::HookSend, send);
AGP_INTERPOSE(agp::hooks::HookRecv, recv);
AGP_INTERPOSE(agp::hooks::HookSendto, sendto);
AGP_INTERPOSE(agp::hooks::HookRecvfrom, recvfrom);
AGP_INTERPOSE(agp::hooks::HookPosixSpawn, posix_spawn);
AGP_INTERPOSE(agp::hooks::HookPosixSpawnp, posix_spawnp);
AGP_INTERPOSE(agp::hooks::HookExecve, execve);
