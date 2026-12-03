// Fake-IP allocator with a cross-process shared table.
//
// Electron splits work across processes: DNS resolution may happen in one
// process while connect() happens in the sandboxed NetworkService. The shared
// table (a small mmap'ed file in /tmp) lets connect() recover the hostname.
#pragma once

#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

#include "core/Config.hpp"
#include "core/Logger.hpp"
#include "core/Paths.hpp"

namespace agp {

class FakeIP {
  public:
    static FakeIP& Instance() {
        static FakeIP instance;
        return instance;
    }

    struct Fictitious {
        uint32_t base = 0;
        uint32_t mask = 0;
        uint32_t network_size = 0;
        bool valid = false;
    };

    static std::string IpToString(uint32_t ip_network_order) {
        char buffer[INET_ADDRSTRLEN] = {0};
        in_addr address {};
        address.s_addr = ip_network_order;
        if (::inet_ntop(AF_INET, &address, buffer, sizeof(buffer)) == nullptr) return std::string();
        return std::string(buffer);
    }

    bool IsFakeIp(uint32_t ip_network_order) {
        EnsureInitialized();
        const uint32_t ip = ntohl(ip_network_order);
        return info_.valid && (ip & info_.mask) == info_.base;
    }

    // Returns the network-order IPv4 address, or 0 if allocation failed.
    uint32_t Alloc(const std::string& domain) {
        if (domain.empty()) return 0;
        EnsureInitialized();
        if (!info_.valid || info_.network_size <= 2) return 0;

        std::lock_guard<std::mutex> lock(mutex_);

        auto cached = domain_to_ip_.find(domain);
        if (cached != domain_to_ip_.end()) {
            return htonl(cached->second);
        }

        uint32_t ip = 0;
        // The shared cursor makes allocations unique across Electron processes.
        if (!SharedAllocLocked(domain, &ip)) {
            uint32_t offset = cursor_++;
            if (offset == 0) offset = 1;
            if (cursor_ >= info_.network_size - 1) cursor_ = 1;
            if (offset >= kSharedCapacity) offset = 1 + (offset % (kSharedCapacity - 1));
            ip = info_.base | offset;
        }
        if (ip == 0) return 0;

        auto previous = ip_to_domain_.find(ip);
        if (previous != ip_to_domain_.end()) {
            domain_to_ip_.erase(previous->second);
        }
        ip_to_domain_[ip] = domain;
        domain_to_ip_[domain] = ip;

        if (Logger::IsEnabled(LogLevel::Debug)) {
            Logger::Debug("FakeIP: alloc " + IpToString(htonl(ip)) + " -> " + domain);
        }
        return htonl(ip);
    }

    std::string Lookup(uint32_t ip_network_order) {
        EnsureInitialized();
        if (!info_.valid) return std::string();
        const uint32_t ip = ntohl(ip_network_order);

        std::lock_guard<std::mutex> lock(mutex_);
        auto it = ip_to_domain_.find(ip);
        if (it != ip_to_domain_.end()) return it->second;

        std::string domain;
        if (SharedLookupLocked(ip, &domain) && !domain.empty()) {
            ip_to_domain_[ip] = domain;
            domain_to_ip_[domain] = ip;
            if (Logger::IsEnabled(LogLevel::Debug)) {
                Logger::Debug("FakeIP: shared hit " + IpToString(ip_network_order) + " -> " + domain);
            }
            return domain;
        }

        if ((ip & info_.mask) == info_.base) {
            Logger::Warn("FakeIP: lookup miss for fake address " + IpToString(ip_network_order) +
                         " (evicted or never allocated in this session)");
        }
        return std::string();
    }

    // Test / reconfiguration hook.
    void Reset() {
        std::lock_guard<std::mutex> lock(mutex_);
        info_ = Fictitious {};
        ip_to_domain_.clear();
        domain_to_ip_.clear();
        cursor_ = 1;
        initialized_ = false;
        if (map_ != nullptr) {
            ::munmap(map_, map_size_);
            map_ = nullptr;
        }
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
        map_size_ = 0;
    }

  private:
    static constexpr uint32_t kMagic = 0x41475046;  // "AGPF"
    static constexpr uint32_t kVersion = 1;
    static constexpr uint32_t kSharedCapacity = 4096;
    static constexpr size_t kDomainMax = 255;

    struct SharedEntry {
        uint32_t ip = 0;
        uint32_t reserved = 0;
        uint64_t tick = 0;
        char domain[kDomainMax + 1] = {0};
    };

    struct SharedHeader {
        uint32_t magic = 0;
        uint32_t version = 0;
        uint32_t base = 0;
        uint32_t mask = 0;
        uint32_t capacity = 0;
        uint32_t cursor = 0;
        uint64_t generation = 0;
    };

    struct SharedTable {
        SharedHeader header;
        SharedEntry entries[kSharedCapacity];
    };

    void EnsureInitialized() {
        if (initialized_) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if (initialized_) return;

        ParseCidr(Config::Instance().fakeIp.cidr, &info_);
        cursor_ = 1;

        // Shared table is best-effort: sandbox limitations must not disable FakeIP.
        if (info_.valid) {
            const std::string path = agp::FakeIpMapPath();
            agp::EnsureDir(agp::RuntimeDir());
            fd_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
            if (fd_ >= 0) {
                const size_t size = sizeof(SharedTable);
                if (::ftruncate(fd_, static_cast<off_t>(size)) == 0) {
                    void* mapped = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
                    if (mapped != MAP_FAILED) {
                        map_ = static_cast<SharedTable*>(mapped);
                        map_size_ = size;
                        ::flock(fd_, LOCK_EX);
                        if (map_->header.magic != kMagic || map_->header.version != kVersion ||
                            map_->header.base != info_.base || map_->header.mask != info_.mask ||
                            map_->header.capacity != kSharedCapacity) {
                            std::memset(map_, 0, size);
                            map_->header.magic = kMagic;
                            map_->header.version = kVersion;
                            map_->header.base = info_.base;
                            map_->header.mask = info_.mask;
                            map_->header.capacity = kSharedCapacity;
                            map_->header.cursor = 1;
                            ++map_->header.generation;
                        }
                        ::flock(fd_, LOCK_UN);
                    }
                }
            }
        }

        initialized_ = true;
        Logger::Info("FakeIP: cidr=" + Config::Instance().fakeIp.cidr +
                     ", shared=" + std::string(map_ != nullptr ? "on" : "off"));
    }

    bool ParseCidr(const std::string& cidr, Fictitious* out) {
        if (out == nullptr) return false;
        size_t slash = cidr.find('/');
        if (slash == std::string::npos) return false;
        uint32_t bits = 0;
        if (!ProxyRules::TryParseUInt32(std::string_view(cidr).substr(slash + 1), &bits, 10) || bits > 32) {
            return false;
        }
        in_addr address {};
        const std::string ip = cidr.substr(0, slash);
        if (::inet_pton(AF_INET, ip.c_str(), &address) != 1) return false;
        out->base = ntohl(address.s_addr);
        out->mask = bits == 0 ? 0 : (0xFFFFFFFFu << (32 - bits));
        out->base &= out->mask;
        out->network_size = ~out->mask + 1;
        out->valid = out->network_size > 2;
        return out->valid;
    }

    static uint64_t NowMs() {
        struct timespec ts {};
        ::clock_gettime(CLOCK_MONOTONIC, &ts);
        return static_cast<uint64_t>(ts.tv_sec) * 1000u + static_cast<uint64_t>(ts.tv_nsec / 1000000);
    }

    bool SharedLookupLocked(uint32_t ip, std::string* out_domain) {
        if (map_ == nullptr || fd_ < 0) return false;
        ::flock(fd_, LOCK_SH);
        uint64_t best_tick = 0;
        const SharedEntry* best = nullptr;
        for (uint32_t i = 0; i < kSharedCapacity; ++i) {
            const SharedEntry& entry = map_->entries[i];
            if (entry.ip == ip && entry.domain[0] != '\0' && entry.tick >= best_tick) {
                best_tick = entry.tick;
                best = &entry;
            }
        }
        std::string result;
        if (best != nullptr) result.assign(best->domain);
        ::flock(fd_, LOCK_UN);

        if (result.empty()) return false;
        if (out_domain != nullptr) *out_domain = result;
        return true;
    }

    bool SharedAllocLocked(const std::string& domain, uint32_t* out_ip) {
        if (map_ == nullptr || fd_ < 0 || out_ip == nullptr) return false;
        ::flock(fd_, LOCK_EX);

        // Reuse a mapping published by another process.
        for (uint32_t i = 0; i < kSharedCapacity; ++i) {
            const SharedEntry& entry = map_->entries[i];
            if (entry.ip != 0 && entry.domain[0] != '\0' && domain == entry.domain) {
                ip_to_domain_[entry.ip] = domain;
                domain_to_ip_[domain] = entry.ip;
                *out_ip = entry.ip;
                ::flock(fd_, LOCK_UN);
                return true;
            }
        }

        const uint32_t capacity =
            std::min<uint32_t>(kSharedCapacity, info_.network_size > 2 ? info_.network_size - 2 : 1);
        if (capacity < 2) {
            ::flock(fd_, LOCK_UN);
            return false;
        }

        uint32_t offset = map_->header.cursor;
        if (offset < 1 || offset >= capacity) offset = 1;
        map_->header.cursor = offset + 1;
        if (map_->header.cursor >= capacity) map_->header.cursor = 1;

        const uint32_t ip = info_.base | offset;
        SharedEntry& entry = map_->entries[offset % kSharedCapacity];
        entry.ip = ip;
        entry.tick = NowMs();
        std::memset(entry.domain, 0, sizeof(entry.domain));
        const size_t n = std::min(domain.size(), kDomainMax);
        std::memcpy(entry.domain, domain.data(), n);
        entry.domain[n] = '\0';

        ::flock(fd_, LOCK_UN);
        *out_ip = ip;
        return true;
    }

    Fictitious info_ {};
    bool initialized_ = false;
    uint32_t cursor_ = 1;
    std::mutex mutex_;
    std::unordered_map<uint32_t, std::string> ip_to_domain_;
    std::unordered_map<std::string, uint32_t> domain_to_ip_;

    int fd_ = -1;
    SharedTable* map_ = nullptr;
    size_t map_size_ = 0;
};

}  // namespace agp
