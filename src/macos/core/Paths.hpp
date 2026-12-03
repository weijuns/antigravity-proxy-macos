// Antigravity-Proxy for macOS
// Path helpers shared by the injected dylib and the launcher.
#pragma once

#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <pwd.h>
#include <mach-o/dyld.h>

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

namespace agp {

inline std::string EnvOr(const char* name, const std::string& fallback) {
    const char* v = std::getenv(name);
    if (v != nullptr && *v != '\0') return std::string(v);
    return fallback;
}

inline std::string HomeDir() {
    if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
        return std::string(home);
    }
    if (passwd* pw = getpwuid(getuid()); pw != nullptr && pw->pw_dir != nullptr) {
        return std::string(pw->pw_dir);
    }
    return "/tmp";
}

inline std::string JoinPath(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    if (a.back() == '/') return a + b;
    return a + "/" + b;
}

inline bool FileExists(const std::string& path) {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

inline bool DirExists(const std::string& path) {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

inline bool EnsureDir(const std::string& path, mode_t mode = 0700) {
    if (path.empty()) return false;
    if (DirExists(path)) return true;

    std::string current;
    for (size_t i = 0; i < path.size(); ++i) {
        current.push_back(path[i]);
        if (path[i] == '/' && current.size() > 1) {
            std::string dir = current;
            if (!dir.empty() && dir.back() == '/') dir.pop_back();
            if (!dir.empty() && !DirExists(dir)) {
                if (::mkdir(dir.c_str(), mode) != 0 && errno != EEXIST) return false;
            }
        }
    }
    if (::mkdir(path.c_str(), mode) != 0 && errno != EEXIST) return false;
    return DirExists(path);
}

inline std::string ReadFile(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (f == nullptr) return std::string();
    std::string data;
    char buffer[8192];
    size_t n = 0;
    while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0) {
        data.append(buffer, n);
    }
    std::fclose(f);
    return data;
}

inline bool WriteFile(const std::string& path, const std::string& data, mode_t mode = 0644) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (f == nullptr) return false;
    const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    std::fclose(f);
    if (ok) ::chmod(path.c_str(), mode);
    return ok;
}

inline std::string ExecutablePath() {
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    if (size == 0) return std::string();
    std::vector<char> buffer(size + 1, '\0');
    if (_NSGetExecutablePath(buffer.data(), &size) != 0) return std::string();
    char resolved[PATH_MAX];
    if (::realpath(buffer.data(), resolved) != nullptr) return std::string(resolved);
    return std::string(buffer.data());
}

inline std::string BaseName(const std::string& path) {
    if (path.empty()) return std::string();
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

inline std::string ProcessName() {
    std::string name = BaseName(ExecutablePath());
    if (!name.empty()) return name;
    const char* prog = ::getprogname();
    return prog != nullptr ? std::string(prog) : std::string("unknown");
}

// Stable application data directory. It lives outside Antigravity.app so that
// Squirrel auto-updates (which replace the whole bundle) cannot wipe it.
inline std::string AppSupportDir() {
    return EnvOr("AGP_APP_SUPPORT_DIR", JoinPath(HomeDir(), "Library/Application Support/AntigravityProxy"));
}

inline std::string LogDir() {
    return EnvOr("AGP_LOG_DIR", JoinPath(HomeDir(), "Library/Logs/AntigravityProxy"));
}

// /tmp is reachable from Chromium's sandboxed NetworkService, so it is the
// reliable place for cross-process fake-IP state and sandbox log fallback.
inline std::string RuntimeDir() {
    char fallback[256];
    std::snprintf(fallback, sizeof(fallback), "/tmp/antigravity-proxy-%u", static_cast<unsigned>(getuid()));
    return EnvOr("AGP_RUNTIME_DIR", fallback);
}

inline std::string ConfigPath() {
    return EnvOr("AGP_CONFIG_PATH", JoinPath(AppSupportDir(), "config.json"));
}

inline std::string DylibPath() {
    return EnvOr("AGP_DYLIB_PATH", JoinPath(AppSupportDir(), "libantigravity_proxy.dylib"));
}

inline std::string FakeIpMapPath() {
    return EnvOr("AGP_FAKEIP_MAP", JoinPath(RuntimeDir(), "fakeip.map"));
}

inline std::string TodayLogName() {
    time_t now = ::time(nullptr);
    struct tm tm_now {};
    ::localtime_r(&now, &tm_now);
    char name[64];
    std::snprintf(name, sizeof(name), "proxy-%04d%02d%02d.log",
                  tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday);
    return std::string(name);
}

}  // namespace agp
