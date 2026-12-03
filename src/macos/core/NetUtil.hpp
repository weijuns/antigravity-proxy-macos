// Socket address helpers (macOS/POSIX).
#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <cctype>
#include <cstring>
#include <string>
#include <string_view>

namespace agp {

inline std::string ToLowerAscii(std::string s) {
    for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

inline bool IsIpv4Loopback(const in_addr& address) {
    return (ntohl(address.s_addr) >> 24) == 127;
}

inline bool IsIpv6Loopback(const in6_addr& address) {
    if (IN6_IS_ADDR_LOOPBACK(&address)) return true;
    if (!IN6_IS_ADDR_V4MAPPED(&address)) return false;
    in_addr v4 {};
    std::memcpy(&v4, reinterpret_cast<const unsigned char*>(&address) + 12, sizeof(v4));
    return IsIpv4Loopback(v4);
}

inline std::string NormalizeHost(std::string host) {
    for (char& ch : host) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    while (!host.empty() && host.back() == '.') host.pop_back();
    if (host.size() >= 2 && host.front() == '[' && host.back() == ']') {
        host = host.substr(1, host.size() - 2);
    }
    return host;
}

inline bool IsLoopbackHost(std::string_view host) {
    const std::string normalized = NormalizeHost(std::string(host));
    if (normalized == "localhost") return true;

    in_addr v4 {};
    if (::inet_pton(AF_INET, normalized.c_str(), &v4) == 1) return IsIpv4Loopback(v4);

    in6_addr v6 {};
    if (::inet_pton(AF_INET6, normalized.c_str(), &v6) == 1) return IsIpv6Loopback(v6);
    return false;
}

inline bool IsIpLiteralHost(std::string_view host) {
    const std::string normalized = NormalizeHost(std::string(host));
    in_addr v4 {};
    if (::inet_pton(AF_INET, normalized.c_str(), &v4) == 1) return true;
    in6_addr v6 {};
    return ::inet_pton(AF_INET6, normalized.c_str(), &v6) == 1;
}

inline bool IsLoopbackSockaddr(const sockaddr* address, socklen_t length) {
    if (address == nullptr || length < sizeof(address->sa_family)) return false;
    if (address->sa_family == AF_INET) {
        if (length < sizeof(sockaddr_in)) return false;
        return IsIpv4Loopback(reinterpret_cast<const sockaddr_in*>(address)->sin_addr);
    }
    if (address->sa_family == AF_INET6) {
        if (length < sizeof(sockaddr_in6)) return false;
        return IsIpv6Loopback(reinterpret_cast<const sockaddr_in6*>(address)->sin6_addr);
    }
    return false;
}

inline bool IsIpv4MappedSockaddr(const sockaddr* address) {
    if (address == nullptr || address->sa_family != AF_INET6) return false;
    return IN6_IS_ADDR_V4MAPPED(&reinterpret_cast<const sockaddr_in6*>(address)->sin6_addr) != 0;
}

// Fills host (without brackets) and port. Returns false for unsupported families.
inline bool SockaddrToHostPort(const sockaddr* address, socklen_t length,
                               std::string* host, uint16_t* port, bool* is_ipv6) {
    if (address == nullptr) return false;
    if (host != nullptr) host->clear();
    if (port != nullptr) *port = 0;
    if (is_ipv6 != nullptr) *is_ipv6 = false;

    if (address->sa_family == AF_INET) {
        if (length < sizeof(sockaddr_in)) return false;
        const auto* v4 = reinterpret_cast<const sockaddr_in*>(address);
        char buf[INET_ADDRSTRLEN] = {0};
        if (::inet_ntop(AF_INET, &v4->sin_addr, buf, sizeof(buf)) == nullptr) return false;
        if (host != nullptr) *host = buf;
        if (port != nullptr) *port = ntohs(v4->sin_port);
        return true;
    }
    if (address->sa_family == AF_INET6) {
        if (length < sizeof(sockaddr_in6)) return false;
        const auto* v6 = reinterpret_cast<const sockaddr_in6*>(address);
        char buf[INET6_ADDRSTRLEN] = {0};
        if (::inet_ntop(AF_INET6, &v6->sin6_addr, buf, sizeof(buf)) == nullptr) return false;
        if (host != nullptr) *host = buf;
        if (port != nullptr) *port = ntohs(v6->sin6_port);
        if (is_ipv6 != nullptr) *is_ipv6 = true;
        return true;
    }
    return false;
}

inline std::string FormatSockaddr(const sockaddr* address, socklen_t length) {
    std::string host;
    uint16_t port = 0;
    bool is6 = false;
    if (!SockaddrToHostPort(address, length, &host, &port, &is6)) return "?";
    if (is6) return "[" + host + "]:" + std::to_string(port);
    return host + ":" + std::to_string(port);
}

inline bool BuildSockaddrIpv4(const std::string& host, uint16_t port, sockaddr_in* out) {
    if (out == nullptr) return false;
    std::memset(out, 0, sizeof(*out));
    out->sin_len = sizeof(*out);
    out->sin_family = AF_INET;
    out->sin_port = htons(port);
    return ::inet_pton(AF_INET, host.c_str(), &out->sin_addr) == 1;
}

inline bool BuildSockaddrIpv6(const std::string& host, uint16_t port, sockaddr_in6* out) {
    if (out == nullptr) return false;
    std::memset(out, 0, sizeof(*out));
    out->sin6_len = sizeof(*out);
    out->sin6_family = AF_INET6;
    out->sin6_port = htons(port);
    return ::inet_pton(AF_INET6, host.c_str(), &out->sin6_addr) == 1;
}

// Represents an IPv4 address as a v4-mapped IPv6 sockaddr. Used when the
// application socket is AF_INET6 but the configured proxy is an IPv4 literal.
inline bool BuildMappedSockaddr(const sockaddr_in& v4, sockaddr_in6* out) {
    if (out == nullptr) return false;
    std::memset(out, 0, sizeof(*out));
    out->sin6_len = sizeof(*out);
    out->sin6_family = AF_INET6;
    out->sin6_port = v4.sin_port;
    auto* bytes = reinterpret_cast<unsigned char*>(&out->sin6_addr);
    std::memset(bytes, 0, 10);
    bytes[10] = 0xff;
    bytes[11] = 0xff;
    std::memcpy(bytes + 12, &v4.sin_addr, 4);
    return true;
}

inline std::string EndpointKey(const std::string& host, uint16_t port, bool is6) {
    return (is6 ? "[" + host + "]" : host) + ":" + std::to_string(port);
}

}  // namespace agp
