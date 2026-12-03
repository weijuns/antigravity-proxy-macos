// Asynchronous-free, multi-process safe file logger for the injected dylib.
#pragma once

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>

#include "Paths.hpp"

namespace agp {

enum class LogLevel : int {
    Debug = 0,
    Info = 1,
    Warn = 2,
    Error = 3,
};

class Logger {
  public:
    static void SetLevel(LogLevel level) { LevelStorage().store(static_cast<int>(level)); }
    static LogLevel GetLevel() { return static_cast<LogLevel>(LevelStorage().load()); }
    static bool IsEnabled(LogLevel level) { return static_cast<int>(level) >= LevelStorage().load(); }

    static bool SetLevelFromString(const std::string& input) {
        std::string s;
        s.reserve(input.size());
        for (char ch : input) s.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();

        if (s == "debug" || s == "d" || s == "trace" || s == "verbose") {
            SetLevel(LogLevel::Debug);
            return true;
        }
        if (s == "info" || s == "i" || s.empty()) {
            SetLevel(LogLevel::Info);
            return true;
        }
        if (s == "warn" || s == "warning" || s == "w") {
            SetLevel(LogLevel::Warn);
            return true;
        }
        if (s == "error" || s == "err" || s == "e") {
            SetLevel(LogLevel::Error);
            return true;
        }
        return false;
    }

    // Opens the daily log in LogDir(). If the sandboxed process cannot write
    // there, fall back to RuntimeDir() (always /tmp based by default).
    static void Initialize(const std::string& explicitDir = std::string()) {
        std::string dir = explicitDir.empty() ? LogDir() : explicitDir;
        std::string file;
        if (EnsureDir(dir)) {
            file = agp::JoinPath(dir, agp::TodayLogName());
            if (!CanOpen(file)) {
                file.clear();
            }
        }
        if (file.empty()) {
            dir = RuntimeDir();
            if (EnsureDir(dir)) {
                file = agp::JoinPath(dir, agp::TodayLogName());
                if (!CanOpen(file)) file.clear();
            }
        }

        std::lock_guard<std::mutex> lock(Mutex());
        if (FdStorage() >= 0) {
            ::close(FdStorage());
            FdStorage() = -1;
        }
        if (!file.empty()) {
            FdStorage() = ::open(file.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
            LogFilePathStorage() = FdStorage() >= 0 ? file : std::string();
        } else {
            LogFilePathStorage().clear();
        }
    }

    static std::string LogFilePath() {
        std::lock_guard<std::mutex> lock(Mutex());
        return LogFilePathStorage();
    }

    static void Debug(const std::string& message) { Write(LogLevel::Debug, message); }
    static void Info(const std::string& message) { Write(LogLevel::Info, message); }
    static void Warn(const std::string& message) { Write(LogLevel::Warn, message); }
    static void Error(const std::string& message) { Write(LogLevel::Error, message); }

    static void Write(LogLevel level, const std::string& message) {
        if (!IsEnabled(level)) return;

        char stamp[64];
        struct timespec ts {};
        ::clock_gettime(CLOCK_REALTIME, &ts);
        struct tm tm_now {};
        ::localtime_r(&ts.tv_sec, &tm_now);
        std::snprintf(stamp, sizeof(stamp), "%04d-%02d-%02d %02d:%02d:%02d.%03ld",
                      tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday,
                      tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec,
                      ts.tv_nsec / 1000000L);

        static std::string process = agp::ProcessName();
        char prefix[256];
        std::snprintf(prefix, sizeof(prefix), "[%s] [%s] [pid=%d %s] ",
                      stamp, LevelName(level), static_cast<int>(getpid()), process.c_str());

        std::string line;
        line.reserve(std::strlen(prefix) + message.size() + 1);
        line.append(prefix);
        line.append(message);
        line.push_back('\n');

        std::lock_guard<std::mutex> lock(Mutex());
        int fd = FdStorage();
        if (fd < 0) {
            // Last resort: stderr. Chromium redirects it to the app log.
            (void)::write(STDERR_FILENO, line.data(), line.size());
            return;
        }
        const char* data = line.data();
        size_t remaining = line.size();
        while (remaining > 0) {
            ssize_t n = ::write(fd, data, remaining);
            if (n <= 0) break;
            data += n;
            remaining -= static_cast<size_t>(n);
        }
    }

  private:
    static const char* LevelName(LogLevel level) {
        switch (level) {
            case LogLevel::Debug: return "Debug";
            case LogLevel::Info: return "Info";
            case LogLevel::Warn: return "Warn";
            case LogLevel::Error: return "Error";
        }
        return "Info";
    }

    static bool CanOpen(const std::string& file) {
        int fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (fd < 0) return false;
        ::close(fd);
        return true;
    }

    static std::atomic<int>& LevelStorage() {
        static std::atomic<int> level{static_cast<int>(LogLevel::Info)};
        return level;
    }
    static int& FdStorage() {
        static int fd = -1;
        return fd;
    }
    static std::string& LogFilePathStorage() {
        static std::string path;
        return path;
    }
    static std::mutex& Mutex() {
        static std::mutex m;
        return m;
    }
};

}  // namespace agp
