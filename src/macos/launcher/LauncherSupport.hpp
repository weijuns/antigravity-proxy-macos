// Shared launcher helpers: stable file paths, config merging, environment.
#pragma once

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/Config.hpp"
#include "core/NetUtil.hpp"
#include "core/Paths.hpp"

extern char** environ;

namespace agp::launcher {

inline std::string FindAntigravityApp() {
    const std::string override = agp::EnvOr("AGP_APP_PATH", "");
    if (!override.empty() && agp::DirExists(override)) return override;

    const std::vector<std::string> candidates = {
        "/Applications/Antigravity.app",
        "/Applications/Antigravity IDE.app",
        agp::JoinPath(agp::HomeDir(), "Applications/Antigravity.app"),
        agp::JoinPath(agp::HomeDir(), "Applications/Antigravity IDE.app"),
    };
    for (const auto& candidate : candidates) {
        if (agp::DirExists(candidate)) return candidate;
    }
    return std::string();
}

inline std::string AppExecutable(const std::string& app_path) {
    const std::string name = agp::BaseName(app_path);
    std::string exe = name;
    if (exe.size() > 4 && exe.compare(exe.size() - 4, 4, ".app") == 0) exe = exe.substr(0, exe.size() - 4);
    return agp::JoinPath(app_path, "Contents/MacOS/" + exe);
}

inline bool FilesEqual(const std::string& a, const std::string& b) {
    struct stat sa {};
    struct stat sb {};
    if (::stat(a.c_str(), &sa) != 0 || ::stat(b.c_str(), &sb) != 0) return false;
    if (sa.st_size != sb.st_size) return false;
    return agp::ReadFile(a) == agp::ReadFile(b);
}

inline bool CopyFile(const std::string& source, const std::string& target) {
    const std::string data = agp::ReadFile(source);
    if (data.empty()) return false;
    return agp::WriteFile(target, data, 0644);
}

// Keeps the stable runtime files (config + dylib) outside the .app so that
// Squirrel auto-updates cannot remove them.
inline bool EnsureRuntimeFiles(const std::string& bundle_resources, std::string* out_dylib,
                               std::string* out_error) {
    agp::EnsureDir(agp::AppSupportDir());
    agp::EnsureDir(agp::RuntimeDir());
    agp::EnsureDir(agp::LogDir());

    const bool dev_mode = std::getenv("AGP_DEV_MODE") != nullptr;
    if (dev_mode) {
        const std::string dylib = agp::DylibPath();
        const std::string config = agp::ConfigPath();
        if (!agp::FileExists(dylib)) {
            if (out_error != nullptr) *out_error = "Dev mode: dylib not found: " + dylib;
            return false;
        }
        if (!agp::FileExists(config)) {
            if (out_error != nullptr) *out_error = "Dev mode: config not found: " + config;
            return false;
        }
        if (out_dylib != nullptr) *out_dylib = dylib;
        return true;
    }

    const std::string dylib_target = agp::DylibPath();
    const std::string bundled_dylib = agp::JoinPath(bundle_resources, "libantigravity_proxy.dylib");
    if (agp::FileExists(bundled_dylib)) {
        if (!agp::FileExists(dylib_target) || !FilesEqual(bundled_dylib, dylib_target)) {
            if (!CopyFile(bundled_dylib, dylib_target)) {
                if (out_error != nullptr) *out_error = "Failed to install dylib to " + dylib_target;
                return false;
            }
            ::chmod(dylib_target.c_str(), 0755);
        }
    }
    if (!agp::FileExists(dylib_target)) {
        if (out_error != nullptr) *out_error = "libantigravity_proxy.dylib not found in " + bundle_resources;
        return false;
    }
    if (out_dylib != nullptr) *out_dylib = dylib_target;

    const std::string config_target = agp::ConfigPath();
    if (!agp::FileExists(config_target)) {
        const std::string bundled_config = agp::JoinPath(bundle_resources, "config.json");
        if (agp::FileExists(bundled_config) && !CopyFile(bundled_config, config_target)) {
            if (out_error != nullptr) *out_error = "Failed to install default config.json";
            return false;
        }
    }
    if (!agp::FileExists(config_target)) {
        if (out_error != nullptr) *out_error = "config.json not found: " + config_target;
        return false;
    }
    return true;
}

inline std::string ShellValue(const nlohmann::json& value) {
    if (value.is_string()) return value.get<std::string>();
    if (value.is_boolean()) return value.get<bool>() ? "true" : "false";
    if (value.is_number_integer()) return std::to_string(value.get<long long>());
    if (value.is_number_unsigned()) return std::to_string(value.get<unsigned long long>());
    if (value.is_number_float()) {
        std::ostringstream oss;
        oss << value.get<double>();
        return oss.str();
    }
    return value.dump();
}

inline bool ReadJson(const std::string& path, nlohmann::json* out, std::string* error) {
    const std::string content = agp::ReadFile(path);
    if (content.empty()) {
        if (error != nullptr) *error = "Unable to read " + path;
        return false;
    }
    try {
        *out = nlohmann::json::parse(content);
        return true;
    } catch (const std::exception& ex) {
        if (error != nullptr) *error = std::string("Invalid JSON in ") + path + ": " + ex.what();
        return false;
    }
}

inline bool WriteJsonAtomic(const std::string& path, const nlohmann::json& value, std::string* error) {
    const std::string temp = path + ".tmp";
    if (!agp::WriteFile(temp, value.dump(4) + "\n", 0644)) {
        if (error != nullptr) *error = "Unable to write " + temp;
        return false;
    }
    if (::rename(temp.c_str(), path.c_str()) != 0) {
        if (error != nullptr) *error = "Unable to replace " + path;
        return false;
    }
    return true;
}

inline void MergePreservingUser(nlohmann::json* fresh, const nlohmann::json& existing) {
    if (fresh == nullptr) return;
    if (!fresh->is_object() || !existing.is_object()) {
        *fresh = existing;
        return;
    }
    for (auto it = existing.begin(); it != existing.end(); ++it) {
        if (it.key() == "_version" || it.key() == "_build") continue;
        if (fresh->contains(it.key()) && (*fresh)[it.key()].is_object() && it.value().is_object()) {
            MergePreservingUser(&(*fresh)[it.key()], it.value());
        } else {
            (*fresh)[it.key()] = it.value();
        }
    }
}

inline bool MergeConfig(const std::string& fresh_path, const std::string& target_path,
                        std::string* error) {
    nlohmann::json fresh;
    nlohmann::json existing;
    if (!ReadJson(fresh_path, &fresh, error)) return false;

    const bool has_existing = agp::FileExists(target_path) && ReadJson(target_path, &existing, nullptr);
    if (has_existing) {
        const std::string version = fresh.value("_version", "0");
        MergePreservingUser(&fresh, existing);
        fresh["_version"] = version;
        CopyFile(target_path, target_path + ".bak");
    }
    return WriteJsonAtomic(target_path, fresh, error);
}

inline bool SetProxy(const std::string& config_path, const std::string& type,
                     const std::string& host, int port, std::string* error) {
    nlohmann::json root;
    if (agp::FileExists(config_path)) {
        if (!ReadJson(config_path, &root, error)) return false;
    }
    if (!root.is_object()) root = nlohmann::json::object();
    if (!root.contains("proxy") || !root["proxy"].is_object()) root["proxy"] = nlohmann::json::object();
    root["proxy"]["type"] = type;
    root["proxy"]["host"] = host;
    root["proxy"]["port"] = port;
    return WriteJsonAtomic(config_path, root, error);
}

inline std::string ConfigGet(const std::string& config_path, const std::string& dotted_key,
                             std::string* error) {
    nlohmann::json root;
    if (!ReadJson(config_path, &root, error)) return std::string();
    nlohmann::json current = root;
    std::stringstream stream(dotted_key);
    std::string part;
    while (std::getline(stream, part, '.')) {
        if (!current.is_object() || !current.contains(part)) {
            if (error != nullptr) *error = "Key not found: " + dotted_key;
            return std::string();
        }
        current = current[part];
    }
    return ShellValue(current);
}

inline std::string QuoteProxyHost(const std::string& host) {
    if (host.find(':') != std::string::npos && !(host.size() >= 2 && host.front() == '[')) {
        return "[" + host + "]";
    }
    return host;
}

inline std::string ChromiumProxyServer(const Config& config) {
    const std::string scheme = ToLowerAscii(config.proxy.type) == "http" ? "http" : "socks5";
    return scheme + "://" + QuoteProxyHost(config.proxy.host) + ":" + std::to_string(config.proxy.port);
}

inline std::string ChromiumBypassList(const Config& config) {
    std::vector<std::string> parts = {"localhost", "127.0.0.1", "::1", "<local>", "*.local", ".local"};
    const std::string proxy_host = NormalizeHost(config.proxy.host);
    if (!proxy_host.empty()) parts.push_back(proxy_host);

    for (const auto& rule : config.rules.routing.rules) {
        if (!rule.enabled || ToLowerAscii(rule.action) != "direct") continue;
        for (const auto& domain : rule.domains) {
            std::string d = ToLowerAscii(domain);
            if (d.empty()) continue;
            if (d.rfind(".", 0) == 0) d = "*" + d;
            parts.push_back(d);
        }
        for (const auto& cidr : rule.ip_cidrs_v4) parts.push_back(cidr);
        for (const auto& cidr : rule.ip_cidrs_v6) parts.push_back(cidr);
    }
    if (config.rules.routing.use_default_private) {
        parts.insert(parts.end(), {"10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16",
                                   "127.0.0.0/8", "169.254.0.0/16", "fc00::/7", "fe80::/10"});
    }

    std::string result;
    for (const auto& part : parts) {
        if (!result.empty()) result.push_back(';');
        result += part;
    }
    return result;
}

inline std::string BuildNoProxyValue(const Config& config) {
    std::string result = "127.0.0.1,localhost,::1,*.local,.local";
    for (const auto& rule : config.rules.routing.rules) {
        if (!rule.enabled || ToLowerAscii(rule.action) != "direct") continue;
        for (const auto& domain : rule.domains) {
            std::string d = ToLowerAscii(domain);
            if (d.empty()) continue;
            if (d.rfind("*.", 0) == 0) d = d.substr(1);
            result += "," + d;
        }
        for (const auto& cidr : rule.ip_cidrs_v4) result += "," + cidr;
        for (const auto& cidr : rule.ip_cidrs_v6) result += "," + cidr;
    }
    if (config.rules.routing.use_default_private) {
        result += ",10.0.0.0/8,172.16.0.0/12,192.168.0.0/16,169.254.0.0/16,fc00::/7,fe80::/10";
    }
    return result;
}

inline std::vector<std::string> BuildEnvironment(const Config& config, const std::string& dylib_path,
                                                 const std::string& config_path) {
    std::vector<std::string> environment;
    for (char** item = environ; item != nullptr && *item != nullptr; ++item) {
        environment.emplace_back(*item);
    }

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

    std::string existing_dyld;
    const std::string dyld_prefix = "DYLD_INSERT_LIBRARIES=";
    for (const auto& entry : environment) {
        if (entry.rfind(dyld_prefix, 0) == 0) {
            existing_dyld = entry.substr(dyld_prefix.size());
            break;
        }
    }
    std::string dyld_value = dylib_path;
    if (!existing_dyld.empty() && existing_dyld.find(dylib_path) == std::string::npos) {
        dyld_value += ":" + existing_dyld;
    }
    set_or_replace("DYLD_INSERT_LIBRARIES", dyld_value);

    const std::string url = config.ProxyUrl();
    set_or_replace("HTTPS_PROXY", url);
    set_or_replace("HTTP_PROXY", url);
    set_or_replace("ALL_PROXY", url);
    set_or_replace("https_proxy", url);
    set_or_replace("http_proxy", url);
    set_or_replace("all_proxy", url);
    const std::string no_proxy = BuildNoProxyValue(config);
    set_or_replace("NO_PROXY", no_proxy);
    set_or_replace("no_proxy", no_proxy);

    set_or_replace("AGP_CONFIG_PATH", config_path);
    set_or_replace("AGP_DYLIB_PATH", dylib_path);
    set_or_replace("AGP_APP_SUPPORT_DIR", agp::AppSupportDir());
    set_or_replace("AGP_LOG_DIR", agp::LogDir());
    set_or_replace("AGP_RUNTIME_DIR", agp::RuntimeDir());
    set_or_replace("AGP_LAUNCHED_BY", "launcher");
    return environment;
}

inline std::vector<char*> ToCharPointers(std::vector<std::string>& environment) {
    std::vector<char*> pointers;
    pointers.reserve(environment.size() + 1);
    for (auto& item : environment) pointers.push_back(item.data());
    pointers.push_back(nullptr);
    return pointers;
}

// Quick TCP reachability probe used to warn before launching. This must not go
// through the hooks (the launcher is not injected).
inline bool IsProxyReachable(const ProxyConfig& proxy, int timeout_ms) {
    addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* result = nullptr;
    const std::string service = std::to_string(proxy.port);
    if (::getaddrinfo(proxy.host.c_str(), service.c_str(), &hints, &result) != 0 || result == nullptr) {
        return false;
    }
    bool reachable = false;
    for (addrinfo* it = result; it != nullptr && !reachable; it = it->ai_next) {
        int fd = ::socket(it->ai_family, it->ai_socktype, it->ai_protocol);
        if (fd < 0) continue;
        int flags = ::fcntl(fd, F_GETFL, 0);
        ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        int rc = ::connect(fd, it->ai_addr, it->ai_addrlen);
        if (rc == 0) {
            reachable = true;
        } else if (errno == EINPROGRESS) {
            struct pollfd pfd {fd, POLLOUT, 0};
            if (::poll(&pfd, 1, timeout_ms) > 0) {
                int error = 0;
                socklen_t len = sizeof(error);
                if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len) == 0 && error == 0) {
                    reachable = true;
                }
            }
        }
        ::close(fd);
    }
    ::freeaddrinfo(result);
    return reachable;
}

inline void AppendLog(const std::string& message) {
    if (!agp::EnsureDir(agp::LogDir())) return;
    const std::string path = agp::JoinPath(agp::LogDir(), "launcher.log");
    std::ofstream out(path, std::ios::app);
    if (!out.is_open()) return;
    time_t now = ::time(nullptr);
    struct tm tm_now {};
    ::localtime_r(&now, &tm_now);
    char stamp[64];
    std::snprintf(stamp, sizeof(stamp), "%04d-%02d-%02d %02d:%02d:%02d",
                  tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday,
                  tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec);
    out << "[" << stamp << "] " << message << "\n";
}

inline std::string DefaultConfigPathForCli() {
    return agp::ConfigPath();
}

}  // namespace agp::launcher
