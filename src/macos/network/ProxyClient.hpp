// SOCKS5 / HTTP CONNECT client + deadline-aware socket I/O.
#pragma once

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <chrono>
#include <cstring>
#include <string>
#include <vector>

#include "core/Config.hpp"
#include "core/Logger.hpp"
#include "core/NetUtil.hpp"

namespace agp {

using SteadyClock = std::chrono::steady_clock;

inline int NormalizeTimeoutMs(int timeout_ms) {
    return timeout_ms > 0 ? timeout_ms : 5000;
}

inline int RemainingMs(const SteadyClock::time_point& deadline, int fallback_ms) {
    auto now = SteadyClock::now();
    if (now >= deadline) return 0;
    auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
    if (remaining <= 0) return 0;
    int fallback = NormalizeTimeoutMs(fallback_ms);
    return remaining > fallback ? fallback : static_cast<int>(remaining);
}

namespace io {

inline bool WaitFd(int fd, short events, int timeout_ms) {
    if (timeout_ms <= 0) return false;
    struct pollfd pfd {};
    pfd.fd = fd;
    pfd.events = events;
    for (;;) {
        int rc = ::poll(&pfd, 1, timeout_ms);
        if (rc > 0) return (pfd.revents & (events | POLLERR | POLLHUP)) != 0;
        if (rc == 0) return false;
        if (errno != EINTR) return false;
    }
}

inline bool SendAll(int fd, const void* data, size_t length, int timeout_ms) {
    auto deadline = SteadyClock::now() + std::chrono::milliseconds(NormalizeTimeoutMs(timeout_ms));
    const char* cursor = static_cast<const char*>(data);
    size_t remaining = length;
    while (remaining > 0) {
        ssize_t n = ::send(fd, cursor, remaining, 0);
        if (n > 0) {
            cursor += n;
            remaining -= static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            int wait = RemainingMs(deadline, timeout_ms);
            if (!WaitFd(fd, POLLOUT, wait)) return false;
            continue;
        }
        return false;
    }
    return true;
}

inline bool RecvExact(int fd, void* data, size_t length, int timeout_ms) {
    auto deadline = SteadyClock::now() + std::chrono::milliseconds(NormalizeTimeoutMs(timeout_ms));
    char* cursor = static_cast<char*>(data);
    size_t remaining = length;
    while (remaining > 0) {
        ssize_t n = ::recv(fd, cursor, remaining, 0);
        if (n > 0) {
            cursor += n;
            remaining -= static_cast<size_t>(n);
            continue;
        }
        if (n == 0) return false;  // peer closed before full payload
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            int wait = RemainingMs(deadline, timeout_ms);
            if (!WaitFd(fd, POLLIN, wait)) return false;
            continue;
        }
        return false;
    }
    return true;
}

inline bool RecvUntil(int fd, std::string* out, const std::string& delimiter,
                      int timeout_ms, size_t max_bytes) {
    if (out == nullptr) return false;
    out->clear();
    auto deadline = SteadyClock::now() + std::chrono::milliseconds(NormalizeTimeoutMs(timeout_ms));
    char buffer[1024];
    while (out->size() < max_bytes) {
        ssize_t n = ::recv(fd, buffer, sizeof(buffer), 0);
        if (n > 0) {
            out->append(buffer, static_cast<size_t>(n));
            if (out->find(delimiter) != std::string::npos) return true;
            continue;
        }
        if (n == 0) return false;
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            int wait = RemainingMs(deadline, timeout_ms);
            if (!WaitFd(fd, POLLIN, wait)) return false;
            continue;
        }
        return false;
    }
    return false;
}

inline void DisableSigPipe(int fd) {
#ifdef SO_NOSIGPIPE
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#else
    (void)fd;
#endif
}

}  // namespace io

namespace proxy {

// Connects the application's own fd to the configured proxy endpoint.
// Handles non-blocking fds and IPv4/IPv6 address-family mismatches.
inline bool ConnectFdToProxy(int fd, const ProxyConfig& config, int app_family, int timeout_ms,
                             int* out_errno = nullptr) {
    int local_error = 0;
    auto fail = [&](int error) {
        local_error = error != 0 ? error : EIO;
        if (out_errno != nullptr) *out_errno = local_error;
        errno = local_error;
        return false;
    };

    io::DisableSigPipe(fd);

    sockaddr_storage storage {};
    socklen_t length = 0;

    in_addr proxy_v4 {};
    in6_addr proxy_v6 {};
    if (::inet_pton(AF_INET, config.host.c_str(), &proxy_v4) == 1) {
        sockaddr_in v4 {};
        v4.sin_len = sizeof(v4);
        v4.sin_family = AF_INET;
        v4.sin_port = htons(static_cast<uint16_t>(config.port));
        v4.sin_addr = proxy_v4;
        if (app_family == AF_INET6) {
            // Dual-stack needed to reach an IPv4 proxy through an AF_INET6 fd.
#ifdef IPV6_V6ONLY
            int zero = 0;
            ::setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &zero, sizeof(zero));
#endif
            sockaddr_in6 mapped {};
            BuildMappedSockaddr(v4, &mapped);
            std::memcpy(&storage, &mapped, sizeof(mapped));
            length = sizeof(mapped);
        } else {
            std::memcpy(&storage, &v4, sizeof(v4));
            length = sizeof(v4);
        }
    } else if (::inet_pton(AF_INET6, config.host.c_str(), &proxy_v6) == 1) {
        if (app_family == AF_INET) {
            return fail(EAFNOSUPPORT);
        }
        sockaddr_in6 v6 {};
        v6.sin6_len = sizeof(v6);
        v6.sin6_family = AF_INET6;
        v6.sin6_port = htons(static_cast<uint16_t>(config.port));
        v6.sin6_addr = proxy_v6;
        std::memcpy(&storage, &v6, sizeof(v6));
        length = sizeof(v6);
    } else {
        addrinfo hints {};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* result = nullptr;
        const std::string service = std::to_string(config.port);
        int rc = ::getaddrinfo(config.host.c_str(), service.c_str(), &hints, &result);
        if (rc != 0 || result == nullptr) {
            Logger::Error("Proxy: unable to resolve proxy host " + config.host);
            return fail(EHOSTUNREACH);
        }

        bool selected = false;
        for (addrinfo* it = result; it != nullptr; it = it->ai_next) {
            if (app_family == AF_INET && it->ai_family != AF_INET) continue;
            if (app_family == AF_INET6 && it->ai_family == AF_INET6) {
                std::memcpy(&storage, it->ai_addr, it->ai_addrlen);
                length = static_cast<socklen_t>(it->ai_addrlen);
                selected = true;
                break;
            }
            if (app_family == AF_INET6 && it->ai_family == AF_INET) {
                sockaddr_in6 mapped {};
                BuildMappedSockaddr(*reinterpret_cast<sockaddr_in*>(it->ai_addr), &mapped);
                std::memcpy(&storage, &mapped, sizeof(mapped));
                length = sizeof(mapped);
                selected = true;
                break;
            }
            if (app_family == AF_INET && it->ai_family == AF_INET) {
                std::memcpy(&storage, it->ai_addr, it->ai_addrlen);
                length = static_cast<socklen_t>(it->ai_addrlen);
                selected = true;
                break;
            }
        }
        ::freeaddrinfo(result);
        if (!selected) return fail(EAFNOSUPPORT);
    }

    int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&storage), length);
    if (rc == 0) return true;

    if (errno == EINPROGRESS || errno == EALREADY || errno == EWOULDBLOCK) {
        if (!io::WaitFd(fd, POLLOUT, NormalizeTimeoutMs(timeout_ms))) {
            return fail(ETIMEDOUT);
        }
        int so_error = 0;
        socklen_t so_len = sizeof(so_error);
        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error, &so_len) != 0) {
            return fail(errno);
        }
        if (so_error != 0) return fail(so_error);
        return true;
    }
    return fail(errno);
}

inline std::vector<uint8_t> Socks5Address(const std::string& host, uint16_t port) {
    std::vector<uint8_t> out;
    in_addr v4 {};
    in6_addr v6 {};
    if (::inet_pton(AF_INET, host.c_str(), &v4) == 1) {
        out.push_back(0x01);
        const auto* bytes = reinterpret_cast<const uint8_t*>(&v4);
        out.insert(out.end(), bytes, bytes + 4);
    } else if (::inet_pton(AF_INET6, host.c_str(), &v6) == 1) {
        out.push_back(0x04);
        const auto* bytes = reinterpret_cast<const uint8_t*>(&v6);
        out.insert(out.end(), bytes, bytes + 16);
    } else {
        out.push_back(0x03);
        const size_t size = host.size() > 255 ? 255 : host.size();
        out.push_back(static_cast<uint8_t>(size));
        out.insert(out.end(), host.begin(), host.begin() + static_cast<long>(size));
    }
    out.push_back(static_cast<uint8_t>((port >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(port & 0xFF));
    return out;
}

inline bool Socks5Handshake(int fd, const std::string& target_host, uint16_t target_port,
                            int budget_ms) {
    if (target_host.empty()) return false;
    const int send_timeout = NormalizeTimeoutMs(Config::Instance().timeout.send_ms);
    const int recv_timeout = NormalizeTimeoutMs(Config::Instance().timeout.recv_ms);
    const int budget = budget_ms > 0 ? budget_ms : (Config::Instance().timeout.connect_ms +
                                                     send_timeout + recv_timeout);
    auto deadline = SteadyClock::now() + std::chrono::milliseconds(NormalizeTimeoutMs(budget));

    auto step = [&](int fallback) { return RemainingMs(deadline, fallback); };

    const uint8_t greeting[3] = {0x05, 0x01, 0x00};
    if (!io::SendAll(fd, greeting, sizeof(greeting), step(send_timeout))) {
        Logger::Error("SOCKS5: send greeting failed, fd=" + std::to_string(fd));
        return false;
    }
    uint8_t auth_reply[2] = {0, 0};
    if (!io::RecvExact(fd, auth_reply, sizeof(auth_reply), step(recv_timeout))) {
        Logger::Error("SOCKS5: recv auth reply failed, fd=" + std::to_string(fd));
        return false;
    }
    if (auth_reply[0] != 0x05 || auth_reply[1] != 0x00) {
        Logger::Error("SOCKS5: proxy requires unsupported auth, method=" + std::to_string(auth_reply[1]));
        return false;
    }

    std::vector<uint8_t> request;
    request.push_back(0x05);
    request.push_back(0x01);
    request.push_back(0x00);
    auto address = Socks5Address(target_host, target_port);
    request.insert(request.end(), address.begin(), address.end());

    if (!io::SendAll(fd, request.data(), request.size(), step(send_timeout))) {
        Logger::Error("SOCKS5: send CONNECT failed, fd=" + std::to_string(fd));
        return false;
    }

    uint8_t reply[4] = {0, 0, 0, 0};
    if (!io::RecvExact(fd, reply, sizeof(reply), step(recv_timeout))) {
        Logger::Error("SOCKS5: recv CONNECT reply failed, fd=" + std::to_string(fd));
        return false;
    }
    if (reply[0] != 0x05) {
        Logger::Error("SOCKS5: invalid reply version " + std::to_string(reply[0]));
        return false;
    }
    if (reply[1] != 0x00) {
        Logger::Error("SOCKS5: CONNECT rejected, code=" + std::to_string(reply[1]) +
                      ", target=" + target_host + ":" + std::to_string(target_port));
        return false;
    }

    size_t remaining = 0;
    if (reply[3] == 0x01) remaining = 4;
    else if (reply[3] == 0x04) remaining = 16;
    else if (reply[3] == 0x03) {
        uint8_t length = 0;
        if (!io::RecvExact(fd, &length, 1, step(recv_timeout))) return false;
        remaining = length;
    } else {
        Logger::Error("SOCKS5: unknown address type " + std::to_string(reply[3]));
        return false;
    }
    std::vector<uint8_t> discard(remaining + 2);  // bound address + port
    if (!discard.empty() && !io::RecvExact(fd, discard.data(), discard.size(), step(recv_timeout))) {
        Logger::Error("SOCKS5: recv bound address failed, fd=" + std::to_string(fd));
        return false;
    }

    if (Logger::IsEnabled(LogLevel::Debug)) {
        Logger::Debug("SOCKS5: tunnel established -> " + target_host + ":" + std::to_string(target_port));
    }
    return true;
}

inline bool HttpConnectHandshake(int fd, const std::string& target_host, uint16_t target_port,
                                 int budget_ms) {
    const int send_timeout = NormalizeTimeoutMs(Config::Instance().timeout.send_ms);
    const int recv_timeout = NormalizeTimeoutMs(Config::Instance().timeout.recv_ms);
    const int budget = budget_ms > 0 ? budget_ms : (Config::Instance().timeout.connect_ms +
                                                     send_timeout + recv_timeout);
    auto deadline = SteadyClock::now() + std::chrono::milliseconds(NormalizeTimeoutMs(budget));

    std::string host_header = target_host;
    in6_addr v6 {};
    if (::inet_pton(AF_INET6, target_host.c_str(), &v6) == 1) host_header = "[" + target_host + "]";

    std::string request = "CONNECT " + host_header + ":" + std::to_string(target_port) +
                          " HTTP/1.1\r\nHost: " + host_header + ":" + std::to_string(target_port) +
                          "\r\nProxy-Connection: keep-alive\r\n\r\n";

    if (!io::SendAll(fd, request.data(), request.size(), RemainingMs(deadline, send_timeout))) {
        Logger::Error("HTTP CONNECT: send request failed, fd=" + std::to_string(fd));
        return false;
    }

    std::string response;
    if (!io::RecvUntil(fd, &response, "\r\n\r\n", RemainingMs(deadline, recv_timeout), 16 * 1024)) {
        Logger::Error("HTTP CONNECT: recv response failed, fd=" + std::to_string(fd));
        return false;
    }

    const size_t space = response.find(' ');
    if (space == std::string::npos || space + 4 > response.size()) {
        Logger::Error("HTTP CONNECT: malformed response");
        return false;
    }
    int status = 0;
    for (int i = 1; i <= 3; ++i) {
        char ch = response[space + static_cast<size_t>(i)];
        if (ch < '0' || ch > '9') {
            status = -1;
            break;
        }
        status = status * 10 + (ch - '0');
    }
    if (status != 200) {
        Logger::Error("HTTP CONNECT: proxy status=" + std::to_string(status) +
                      ", target=" + target_host + ":" + std::to_string(target_port));
        return false;
    }
    if (Logger::IsEnabled(LogLevel::Debug)) {
        Logger::Debug("HTTP CONNECT: tunnel established -> " + target_host + ":" + std::to_string(target_port));
    }
    return true;
}

inline bool Handshake(int fd, const std::string& target_host, uint16_t target_port) {
    const ProxyConfig& proxy = Config::Instance().proxy;
    const int budget = Config::Instance().timeout.connect_ms + Config::Instance().timeout.send_ms +
                       Config::Instance().timeout.recv_ms;
    if (proxy.type == "http") {
        return HttpConnectHandshake(fd, target_host, target_port, budget);
    }
    return Socks5Handshake(fd, target_host, target_port, budget);
}

}  // namespace proxy

}  // namespace agp
