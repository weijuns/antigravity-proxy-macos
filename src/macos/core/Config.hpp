// Configuration model, compatible with the Windows antigravity-proxy
// config.json schema. macOS-specific defaults are applied during Load().
#pragma once

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <exception>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Logger.hpp"
#include "NetUtil.hpp"
#include "Paths.hpp"

namespace agp {

struct ProxyConfig {
    std::string host = "127.0.0.1";
    int port = 7890;
    std::string type = "socks5";  // socks5 | http
};

struct FakeIPConfig {
    bool enabled = true;
    std::string cidr = "198.18.0.0/15";
};

struct TimeoutConfig {
    int connect_ms = 5000;
    int send_ms = 5000;
    int recv_ms = 5000;
};

struct UpdateConfig {
    bool enabled = false;
    int check_delay_ms = 15000;
    int timeout_ms = 5000;
    bool notify_once = true;
    bool allow_insecure_mirrors = true;
    std::vector<std::string> mirrors = {
        "https://wget.la/",
        "https://rapidgit.jjda.de5.net/",
        "https://fastgit.cc/",
        "https://gitproxy.mrhjx.cn/",
        "https://github.boki.moe/",
        "https://github.ednovas.xyz/",
    };
};

struct RoutingRule {
    std::string name;
    bool enabled = true;
    std::string action = "proxy";  // direct | proxy
    int priority = 0;
    std::vector<std::string> ip_cidrs_v4;
    std::vector<std::string> ip_cidrs_v6;
    std::vector<std::string> domains;
    std::vector<std::string> ports;
    std::vector<std::string> protocols;
};

struct RoutingConfig {
    bool enabled = true;
    std::string priority_mode = "order";  // order | number
    std::string default_action = "proxy";
    bool use_default_private = true;
    std::vector<RoutingRule> rules;
};

struct ProxyRules {
    std::vector<uint16_t> allowed_ports = {80, 443};
    std::string dns_mode = "direct";   // direct | proxy
    std::string ipv6_mode = "proxy";   // proxy | direct | block
    std::string udp_mode = "auto";     // auto | block | direct | proxy
    std::string udp_fallback = "block";  // block | direct
    RoutingConfig routing;

    struct CidrRuleV4 {
        uint32_t network = 0;
        uint32_t mask = 0;
    };
    struct CidrRuleV6 {
        std::array<uint8_t, 16> network {};
        int prefix = 0;
    };
    struct PortRange {
        uint16_t start = 0;
        uint16_t end = 0;
    };
    struct CompiledRoutingRule {
        RoutingRule raw;
        std::vector<CidrRuleV4> v4;
        std::vector<CidrRuleV6> v6;
        std::vector<std::string> domains;
        std::vector<PortRange> port_ranges;
        std::vector<std::string> protocols;
    };

    std::vector<CompiledRoutingRule> compiled_rules;
    std::vector<size_t> compiled_order;

    size_t compiled_valid_cidr_v4 = 0;
    size_t compiled_valid_cidr_v6 = 0;
    size_t compiled_valid_port_ranges = 0;
    size_t compiled_skipped_invalid_items = 0;

    bool IsPortAllowed(uint16_t port) const {
        if (allowed_ports.empty()) return true;
        return std::binary_search(allowed_ports.begin(), allowed_ports.end(), port);
    }

    static std::string ToLower(std::string s) {
        for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return s;
    }

    static bool EndsWith(const std::string& s, const std::string& suffix) {
        if (s.size() < suffix.size()) return false;
        return s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
    }

    static std::string_view TrimView(std::string_view s) {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
        return s;
    }

    static bool TryParseUInt32(std::string_view s, uint32_t* out, int base = 10) {
        if (out == nullptr) return false;
        s = TrimView(s);
        if (s.empty()) return false;
        uint32_t value = 0;
        const char* begin = s.data();
        const char* end = s.data() + s.size();
        auto rc = std::from_chars(begin, end, value, base);
        if (rc.ec != std::errc() || rc.ptr != end) return false;
        *out = value;
        return true;
    }

    static bool ParseIPv4View(std::string_view ip, uint32_t* out_host_order) {
        if (out_host_order == nullptr) return false;
        ip = TrimView(ip);
        uint32_t parts[4] = {0, 0, 0, 0};
        size_t start = 0;
        for (int i = 0; i < 4; ++i) {
            size_t end = ip.find('.', start);
            if (end == std::string_view::npos && i != 3) return false;
            std::string_view token = (end == std::string_view::npos) ? ip.substr(start)
                                                                     : ip.substr(start, end - start);
            token = TrimView(token);
            if (token.empty() || token.size() > 3) return false;
            uint32_t value = 0;
            if (!TryParseUInt32(token, &value, 10) || value > 255) return false;
            parts[i] = value;
            if (end == std::string_view::npos) break;
            start = end + 1;
        }
        *out_host_order = (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
        return true;
    }

    static bool ParseIPv4(const std::string& ip, uint32_t* out_host_order) {
        return ParseIPv4View(ip, out_host_order);
    }

    static bool ParseIPv6(const std::string& ip, std::array<uint8_t, 16>* out) {
        if (out == nullptr) return false;
        in6_addr address {};
        if (::inet_pton(AF_INET6, TrimString(ip).c_str(), &address) != 1) return false;
        std::memcpy(out->data(), &address, 16);
        return true;
    }

    static std::string TrimString(const std::string& s) {
        std::string_view v = TrimView(s);
        return std::string(v);
    }

    static bool ParseCidrV4(const std::string& cidr, CidrRuleV4* out) {
        if (out == nullptr) return false;
        size_t slash = cidr.find('/');
        if (slash == std::string::npos) return false;
        uint32_t bits = 0;
        if (!TryParseUInt32(std::string_view(cidr).substr(slash + 1), &bits, 10) || bits > 32) return false;
        uint32_t ip = 0;
        if (!ParseIPv4View(std::string_view(cidr).substr(0, slash), &ip)) return false;
        out->mask = bits == 0 ? 0 : (0xFFFFFFFFu << (32 - bits));
        out->network = ip & out->mask;
        return true;
    }

    static bool ParseCidrV6(const std::string& cidr, CidrRuleV6* out) {
        if (out == nullptr) return false;
        size_t slash = cidr.find('/');
        if (slash == std::string::npos) return false;
        uint32_t bits = 0;
        if (!TryParseUInt32(std::string_view(cidr).substr(slash + 1), &bits, 10) || bits > 128) return false;
        std::array<uint8_t, 16> address {};
        if (!ParseIPv6(std::string(TrimView(std::string_view(cidr).substr(0, slash))), &address)) return false;
        out->network = address;
        out->prefix = static_cast<int>(bits);
        if (bits == 0) {
            out->network.fill(0);
        } else if (bits < 128) {
            int full = static_cast<int>(bits / 8);
            int rem = static_cast<int>(bits % 8);
            if (full < 16) {
                uint8_t mask = rem == 0 ? 0 : static_cast<uint8_t>(0xFF << (8 - rem));
                out->network[full] &= mask;
                for (int i = full + 1; i < 16; ++i) out->network[i] = 0;
            }
        }
        return true;
    }

    static bool MatchCidrV4(uint32_t ip_host_order, const CidrRuleV4& rule) {
        return (ip_host_order & rule.mask) == rule.network;
    }

    static bool MatchCidrV6(const std::array<uint8_t, 16>& ip, const CidrRuleV6& rule) {
        int full = rule.prefix / 8;
        int rem = rule.prefix % 8;
        for (int i = 0; i < full; ++i) {
            if (ip[i] != rule.network[i]) return false;
        }
        if (rem == 0) return true;
        uint8_t mask = static_cast<uint8_t>(0xFF << (8 - rem));
        return (ip[full] & mask) == (rule.network[full] & mask);
    }

    static bool GlobMatch(const std::string& pattern, const std::string& text) {
        size_t p = 0, t = 0, star = std::string::npos, match = 0;
        while (t < text.size()) {
            if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
                ++p;
                ++t;
            } else if (p < pattern.size() && pattern[p] == '*') {
                star = p++;
                match = t;
            } else if (star != std::string::npos) {
                p = star + 1;
                t = ++match;
            } else {
                return false;
            }
        }
        while (p < pattern.size() && pattern[p] == '*') ++p;
        return p == pattern.size();
    }

    static bool MatchDomainPattern(const std::string& pattern, const std::string& host) {
        if (pattern.empty() || host.empty()) return false;
        const bool wildcard = pattern.find('*') != std::string::npos || pattern.find('?') != std::string::npos;
        if (!wildcard && !pattern.empty() && pattern.front() == '.') {
            const size_t root_len = pattern.size() - 1;
            if (host.size() == root_len && host.compare(0, root_len, pattern, 1, root_len) == 0) return true;
            return EndsWith(host, pattern);
        }
        if (!wildcard) return host == pattern;
        return GlobMatch(pattern, host);
    }

    static bool ParsePortRange(const std::string& token, PortRange* out) {
        if (out == nullptr) return false;
        std::string trimmed;
        for (char ch : token) {
            if (!std::isspace(static_cast<unsigned char>(ch))) trimmed.push_back(ch);
        }
        if (trimmed.empty()) return false;
        size_t dash = trimmed.find('-');
        if (dash == std::string::npos) {
            uint32_t v = 0;
            if (!TryParseUInt32(trimmed, &v, 10) || v > 65535) return false;
            out->start = out->end = static_cast<uint16_t>(v);
            return true;
        }
        uint32_t a = 0, b = 0;
        if (!TryParseUInt32(trimmed.substr(0, dash), &a, 10) ||
            !TryParseUInt32(trimmed.substr(dash + 1), &b, 10)) {
            return false;
        }
        if (a > 65535 || b > 65535) return false;
        if (a > b) std::swap(a, b);
        out->start = static_cast<uint16_t>(a);
        out->end = static_cast<uint16_t>(b);
        return true;
    }

    static bool MatchPort(uint16_t port, const std::vector<PortRange>& ranges) {
        if (ranges.empty()) return true;
        if (port == 0) return false;
        for (const auto& r : ranges) {
            if (port >= r.start && port <= r.end) return true;
        }
        return false;
    }

    static bool MatchProtocol(const char* protocol, const std::vector<std::string>& protocols) {
        if (protocols.empty()) return true;
        std::string p = protocol != nullptr ? ToLower(protocol) : "";
        for (const auto& item : protocols) {
            if (p == item) return true;
        }
        return false;
    }

    void CompileRoutingRules() {
        compiled_rules.clear();
        compiled_order.clear();
        compiled_valid_cidr_v4 = 0;
        compiled_valid_cidr_v6 = 0;
        compiled_valid_port_ranges = 0;
        compiled_skipped_invalid_items = 0;

        std::vector<RoutingRule> source = routing.rules;
        if (routing.use_default_private) {
            RoutingRule def;
            def.name = "default-private";
            def.action = "direct";
            def.ip_cidrs_v4 = {"10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16",
                               "127.0.0.0/8", "169.254.0.0/16"};
            def.ip_cidrs_v6 = {"fc00::/7", "fe80::/10", "::1/128"};
            // Applies to UDP as well (upstream v2.6.5): with udp_mode=block the
            // built-in private ranges stay direct, matching TCP semantics.
            def.protocols = {"tcp", "udp"};
            source.insert(source.begin(), std::move(def));
        }

        for (const auto& rule : source) {
            CompiledRoutingRule compiled;
            compiled.raw = rule;
            compiled.raw.action = ToLower(compiled.raw.action);
            compiled.raw.name = compiled.raw.name.empty() ? "(unnamed)" : compiled.raw.name;
            if (compiled.raw.action != "proxy" && compiled.raw.action != "direct") {
                Logger::Warn("Routing: invalid action (" + compiled.raw.action + "), rule=" + compiled.raw.name);
                compiled.raw.action = routing.default_action;
            }
            for (const auto& cidr : rule.ip_cidrs_v4) {
                CidrRuleV4 parsed;
                if (ParseCidrV4(cidr, &parsed)) {
                    compiled.v4.push_back(parsed);
                    ++compiled_valid_cidr_v4;
                } else {
                    ++compiled_skipped_invalid_items;
                    Logger::Warn("Routing: invalid IPv4 CIDR (" + cidr + "), rule=" + compiled.raw.name);
                }
            }
            for (const auto& cidr : rule.ip_cidrs_v6) {
                CidrRuleV6 parsed;
                if (ParseCidrV6(cidr, &parsed)) {
                    compiled.v6.push_back(parsed);
                    ++compiled_valid_cidr_v6;
                } else {
                    ++compiled_skipped_invalid_items;
                    Logger::Warn("Routing: invalid IPv6 CIDR (" + cidr + "), rule=" + compiled.raw.name);
                }
            }
            for (const auto& domain : rule.domains) {
                std::string normalized = ToLower(domain);
                if (!normalized.empty()) compiled.domains.push_back(std::move(normalized));
            }
            for (const auto& port : rule.ports) {
                PortRange parsed;
                if (ParsePortRange(port, &parsed)) {
                    compiled.port_ranges.push_back(parsed);
                    ++compiled_valid_port_ranges;
                } else {
                    ++compiled_skipped_invalid_items;
                    Logger::Warn("Routing: invalid port range (" + port + "), rule=" + compiled.raw.name);
                }
            }
            for (const auto& proto : rule.protocols) {
                std::string normalized = ToLower(proto);
                if (!normalized.empty()) compiled.protocols.push_back(std::move(normalized));
            }
            compiled_rules.push_back(std::move(compiled));
        }

        compiled_order.resize(compiled_rules.size());
        for (size_t i = 0; i < compiled_order.size(); ++i) compiled_order[i] = i;
        if (ToLower(routing.priority_mode) == "number") {
            std::stable_sort(compiled_order.begin(), compiled_order.end(), [&](size_t a, size_t b) {
                return compiled_rules[a].raw.priority > compiled_rules[b].raw.priority;
            });
        }
    }

    bool MatchRouting(const std::string& host, const std::string& ip, bool ip_is_v6, uint16_t port,
                      const char* protocol, std::string* out_action, std::string* out_rule) const {
        if (!routing.enabled) return false;
        std::string action = ToLower(routing.default_action);
        if (action != "proxy" && action != "direct") action = "proxy";

        std::string host_str = host;
        while (!host_str.empty() && host_str.back() == '.') host_str.pop_back();
        if (!host_str.empty()) host_str = ToLower(std::move(host_str));
        const bool has_host = !host_str.empty();
        const bool has_ip = !ip.empty();

        std::array<uint8_t, 16> ip6 {};
        uint32_t ip4 = 0;
        bool ip4_valid = false;
        bool ip6_valid = false;
        if (has_ip) {
            if (ip_is_v6) ip6_valid = ParseIPv6(ip, &ip6);
            else ip4_valid = ParseIPv4(ip, &ip4);
        } else if (!host_str.empty()) {
            ip4_valid = ParseIPv4(host_str, &ip4);
            ip6_valid = !ip4_valid && ParseIPv6(host_str, &ip6);
        }

        for (size_t index : compiled_order) {
            const auto& rule = compiled_rules[index];
            if (!rule.raw.enabled) continue;
            if (!MatchProtocol(protocol, rule.protocols)) continue;
            if (!MatchPort(port, rule.port_ranges)) continue;

            bool matched = false;
            if (has_host && !rule.domains.empty()) {
                for (const auto& pattern : rule.domains) {
                    if (MatchDomainPattern(pattern, host_str)) {
                        matched = true;
                        break;
                    }
                }
            }
            if (!matched && ip4_valid && !rule.v4.empty()) {
                for (const auto& r : rule.v4) {
                    if (MatchCidrV4(ip4, r)) {
                        matched = true;
                        break;
                    }
                }
            }
            if (!matched && ip6_valid && !rule.v6.empty()) {
                for (const auto& r : rule.v6) {
                    if (MatchCidrV6(ip6, r)) {
                        matched = true;
                        break;
                    }
                }
            }
            if (matched) {
                if (out_action != nullptr) *out_action = rule.raw.action.empty() ? action : rule.raw.action;
                if (out_rule != nullptr) *out_rule = rule.raw.name;
                return true;
            }
        }

        if (out_action != nullptr) *out_action = action;
        if (out_rule != nullptr) out_rule->clear();
        return false;
    }
};

class Config {
  public:
    ProxyConfig proxy;
    FakeIPConfig fakeIp;
    TimeoutConfig timeout;
    ProxyRules rules;
    UpdateConfig updates;

    bool trafficLogging = false;
    bool diagnosticsAgentIpProbe = false;
    std::string uiLoadNotify = "once";  // once | none | messagebox
    std::string buildVersion = "0";
    bool childInjection = true;
    std::string childInjectionMode = "filtered";  // filtered | inherit
    std::vector<std::string> childInjectionExclude;
    std::vector<std::string> targetProcesses;

    static Config& Instance() {
        static Config instance;
        return instance;
    }

    bool loaded() const { return loaded_; }
    const std::string& resolvedPath() const { return resolved_path_; }

    bool ShouldInject(const std::string& process_name) const {
        if (targetProcesses.empty()) return true;
        const std::string name = ToLowerAscii(process_name);
        for (const auto& target : targetProcesses) {
            const std::string lower = ToLowerAscii(target);
            if (lower.empty()) continue;
            if (name == lower) return true;
            if (name.find(lower) != std::string::npos) return true;
        }
        return false;
    }

    bool IsChildInjectionExcluded(const std::string& process_name) const {
        const std::string name = ToLowerAscii(process_name);
        for (const auto& item : childInjectionExclude) {
            const std::string lower = ToLowerAscii(item);
            if (lower.empty()) continue;
            if (name == lower || name.find(lower) != std::string::npos) return true;
        }
        return false;
    }

    bool ShouldInjectChildProcess(const std::string& process_name) const {
        if (!childInjection) return false;
        if (IsChildInjectionExcluded(process_name)) return false;
        if (ToLowerAscii(childInjectionMode) == "inherit") return true;
        return ShouldInject(process_name);
    }

    std::string ProxyUrl() const {
        const std::string type = ToLowerAscii(proxy.type) == "http" ? "http" : "socks5";
        return type + "://" + proxy.host + ":" + std::to_string(proxy.port);
    }

    // Returns candidate paths in lookup order.
    static std::vector<std::string> ConfigCandidates() {
        std::vector<std::string> candidates;
        const std::string env = agp::EnvOr("AGP_CONFIG_PATH", "");
        if (!env.empty()) candidates.push_back(env);
        candidates.push_back(agp::JoinPath(agp::AppSupportDir(), "config.json"));

        const std::string exe = agp::ExecutablePath();
        const size_t slash = exe.find_last_of('/');
        if (slash != std::string::npos) {
            candidates.push_back(agp::JoinPath(exe.substr(0, slash), "config.json"));
        }
        candidates.push_back("config.json");
        return candidates;
    }

    bool Load(const std::string& path = std::string()) {
        std::string content;
        std::vector<std::string> candidates;
        if (!path.empty()) {
            candidates.push_back(path);
        } else {
            candidates = ConfigCandidates();
        }

        resolved_path_.clear();
        for (const auto& candidate : candidates) {
            if (!agp::FileExists(candidate)) continue;
            content = agp::ReadFile(candidate);
            if (!content.empty()) {
                resolved_path_ = candidate;
                break;
            }
        }
        if (content.empty()) {
            Logger::Error("Config: unable to open config.json (tried stable app-support path, executable dir and cwd)");
            loaded_ = false;
            return false;
        }

        try {
            nlohmann::json root = nlohmann::json::parse(content);
            ApplyJson(root);
            loaded_ = true;
            Logger::Info("Config: loaded " + resolved_path_);
            LogSummary();
            return true;
        } catch (const std::exception& ex) {
            Logger::Error(std::string("Config: parse failed: ") + ex.what());
            loaded_ = false;
            return false;
        }
    }

  private:
    bool loaded_ = false;
    std::string resolved_path_;

    static std::string StringOr(const nlohmann::json& object, const char* key, const std::string& fallback) {
        auto it = object.find(key);
        if (it == object.end() || !it->is_string()) return fallback;
        return it->get<std::string>();
    }

    static int IntOr(const nlohmann::json& object, const char* key, int fallback) {
        auto it = object.find(key);
        if (it == object.end() || !it->is_number_integer()) return fallback;
        return it->get<int>();
    }

    static bool BoolOr(const nlohmann::json& object, const char* key, bool fallback) {
        auto it = object.find(key);
        if (it == object.end() || !it->is_boolean()) return fallback;
        return it->get<bool>();
    }

    static std::vector<std::string> StringArray(const nlohmann::json& object, const char* key,
                                                const std::vector<std::string>& fallback = {}) {
        auto it = object.find(key);
        if (it == object.end() || !it->is_array()) return fallback;
        std::vector<std::string> result;
        for (const auto& item : *it) {
            if (item.is_string()) result.push_back(item.get<std::string>());
        }
        return result;
    }

    void ApplyJson(const nlohmann::json& root) {
        buildVersion = StringOr(root, "_version", "0");

        const std::string level = StringOr(root, "log_level", "info");
        if (!Logger::SetLevelFromString(level)) {
            Logger::SetLevel(LogLevel::Info);
            Logger::Warn("Config: invalid log_level (" + level + "), fallback to info");
        }

        if (root.contains("proxy") && root["proxy"].is_object()) {
            const auto& p = root["proxy"];
            proxy.host = StringOr(p, "host", "127.0.0.1");
            proxy.port = IntOr(p, "port", 7890);
            proxy.type = ToLowerAscii(StringOr(p, "type", "socks5"));
        }
        if (proxy.host.empty()) proxy.host = "127.0.0.1";
        if (proxy.port < 0 || proxy.port > 65535) proxy.port = 7890;
        if (proxy.type == "https") proxy.type = "http";
        if (proxy.type != "socks5" && proxy.type != "http") proxy.type = "socks5";

        if (root.contains("fake_ip") && root["fake_ip"].is_object()) {
            const auto& f = root["fake_ip"];
            fakeIp.enabled = BoolOr(f, "enabled", true);
            fakeIp.cidr = StringOr(f, "cidr", "198.18.0.0/15");
        }
        if (fakeIp.cidr.empty()) fakeIp.cidr = "198.18.0.0/15";

        if (root.contains("timeout") && root["timeout"].is_object()) {
            const auto& t = root["timeout"];
            timeout.connect_ms = IntOr(t, "connect", 5000);
            timeout.send_ms = IntOr(t, "send", 5000);
            timeout.recv_ms = IntOr(t, "recv", 5000);
        }
        if (timeout.connect_ms <= 0) timeout.connect_ms = 5000;
        if (timeout.send_ms <= 0) timeout.send_ms = 5000;
        if (timeout.recv_ms <= 0) timeout.recv_ms = 5000;

        trafficLogging = BoolOr(root, "traffic_logging", false);
        childInjection = BoolOr(root, "child_injection", true);
        childInjectionMode = ToLowerAscii(StringOr(root, "child_injection_mode", "filtered"));
        if (childInjectionMode != "filtered" && childInjectionMode != "inherit") {
            childInjectionMode = "filtered";
        }
        childInjectionExclude = StringArray(root, "child_injection_exclude");
        targetProcesses = StringArray(root, "target_processes");

        if (root.contains("diagnostics") && root["diagnostics"].is_object()) {
            diagnosticsAgentIpProbe = BoolOr(root["diagnostics"], "agent_ip_probe", false);
        }
        if (root.contains("ui") && root["ui"].is_object()) {
            uiLoadNotify = ToLowerAscii(StringOr(root["ui"], "load_notify", "once"));
        }
        if (uiLoadNotify == "message_box") uiLoadNotify = "messagebox";
        if (uiLoadNotify != "once" && uiLoadNotify != "none" && uiLoadNotify != "messagebox") {
            uiLoadNotify = "once";
        }

        if (root.contains("updates") && root["updates"].is_object()) {
            const auto& u = root["updates"];
            updates.enabled = BoolOr(u, "enabled", false);
            updates.check_delay_ms = IntOr(u, "check_delay_ms", 15000);
            updates.timeout_ms = IntOr(u, "timeout_ms", 5000);
            updates.notify_once = BoolOr(u, "notify_once", true);
            updates.allow_insecure_mirrors = BoolOr(u, "allow_insecure_mirrors", true);
            const auto mirrors = StringArray(u, "mirrors");
            if (!mirrors.empty()) updates.mirrors = mirrors;
        }

        if (root.contains("proxy_rules") && root["proxy_rules"].is_object()) {
            const auto& pr = root["proxy_rules"];
            if (pr.contains("allowed_ports") && pr["allowed_ports"].is_array()) {
                std::vector<uint16_t> ports;
                for (const auto& item : pr["allowed_ports"]) {
                    if (item.is_number_integer()) {
                        int value = item.get<int>();
                        if (value >= 0 && value <= 65535) ports.push_back(static_cast<uint16_t>(value));
                    }
                }
                std::sort(ports.begin(), ports.end());
                ports.erase(std::unique(ports.begin(), ports.end()), ports.end());
                rules.allowed_ports = std::move(ports);
            }
            rules.dns_mode = ToLowerAscii(StringOr(pr, "dns_mode", "direct"));
            rules.ipv6_mode = ToLowerAscii(StringOr(pr, "ipv6_mode", "proxy"));
            rules.udp_mode = ToLowerAscii(StringOr(pr, "udp_mode", "auto"));
            rules.udp_fallback = ToLowerAscii(StringOr(pr, "udp_fallback", "block"));

            if (pr.contains("routing") && pr["routing"].is_object()) {
                const auto& rt = pr["routing"];
                rules.routing.enabled = BoolOr(rt, "enabled", true);
                rules.routing.priority_mode = ToLowerAscii(StringOr(rt, "priority_mode", "order"));
                rules.routing.default_action = ToLowerAscii(StringOr(rt, "default_action", "proxy"));
                rules.routing.use_default_private = BoolOr(rt, "use_default_private", true);
                if (rt.contains("rules") && rt["rules"].is_array()) {
                    for (const auto& item : rt["rules"]) {
                        if (!item.is_object()) continue;
                        RoutingRule rule;
                        rule.name = StringOr(item, "name", "");
                        rule.enabled = BoolOr(item, "enabled", true);
                        rule.action = StringOr(item, "action", "proxy");
                        rule.priority = IntOr(item, "priority", 0);
                        rule.ip_cidrs_v4 = StringArray(item, "ip_cidrs_v4");
                        rule.ip_cidrs_v6 = StringArray(item, "ip_cidrs_v6");
                        rule.domains = StringArray(item, "domains");
                        rule.ports = StringArray(item, "ports");
                        rule.protocols = StringArray(item, "protocols");
                        rules.routing.rules.push_back(std::move(rule));
                    }
                }
            }
        }

        if (rules.dns_mode != "direct" && rules.dns_mode != "proxy") rules.dns_mode = "direct";
        if (rules.ipv6_mode != "proxy" && rules.ipv6_mode != "direct" && rules.ipv6_mode != "block") {
            rules.ipv6_mode = "proxy";
        }
        if (rules.udp_mode != "auto" && rules.udp_mode != "block" && rules.udp_mode != "direct" &&
            rules.udp_mode != "proxy") {
            rules.udp_mode = "auto";
        }
        if (rules.udp_fallback != "block" && rules.udp_fallback != "direct") rules.udp_fallback = "block";
        if (rules.routing.priority_mode != "order" && rules.routing.priority_mode != "number") {
            rules.routing.priority_mode = "order";
        }
        if (rules.routing.default_action != "proxy" && rules.routing.default_action != "direct") {
            rules.routing.default_action = "proxy";
        }
        rules.CompileRoutingRules();
    }

    void LogSummary() const {
        std::string ports;
        for (size_t i = 0; i < rules.allowed_ports.size(); ++i) {
            if (i) ports += ",";
            ports += std::to_string(rules.allowed_ports[i]);
        }
        Logger::Info("Config: proxy=" + proxy.type + "://" + proxy.host + ":" + std::to_string(proxy.port) +
                     ", fake_ip=" + std::string(fakeIp.enabled ? "true" : "false") +
                     ", ports=" + (ports.empty() ? std::string("all") : ports) +
                     ", dns=" + rules.dns_mode +
                     ", ipv6=" + rules.ipv6_mode +
                     ", udp=" + rules.udp_mode + "/" + rules.udp_fallback +
                     ", routing=" + std::string(rules.routing.enabled ? "on" : "off") +
                     ", child_injection=" + std::string(childInjection ? "true" : "false") +
                     ", targets=" + std::to_string(targetProcesses.size()));
    }
};

}  // namespace agp
