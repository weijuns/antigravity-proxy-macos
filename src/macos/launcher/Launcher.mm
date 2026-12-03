// Antigravity Proxy launcher (macOS).
//
// The launcher is the only component that knows where the stable config and
// dylib live. It installs them into Application Support (outside the .app),
// then launches Antigravity with the injected dylib, proxy environment
// variables, and Chromium's --proxy-server switch.
#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "LauncherSupport.hpp"
#include "core/Config.hpp"
#include "core/Logger.hpp"
#include "core/Paths.hpp"

#ifndef AGP_VERSION
#define AGP_VERSION "1.0.0"
#endif

namespace {

enum class Language { Zh, En, Ru };

Language DetectLanguage() {
    NSString* code = [[NSLocale preferredLanguages] firstObject];
    if (code == nil) return Language::En;
    if ([code hasPrefix:@"zh"]) return Language::Zh;
    if ([code hasPrefix:@"ru"]) return Language::Ru;
    return Language::En;
}

const char* L(Language language, const char* zh, const char* en, const char* ru) {
    switch (language) {
        case Language::Zh: return zh;
        case Language::Ru: return ru;
        case Language::En:
        default: return en;
    }
}

int ShowAlert(const std::string& title, const std::string& message,
              const std::vector<std::string>& buttons, NSAlertStyle style = NSAlertStyleInformational) {
    @autoreleasepool {
        NSAlert* alert = [[NSAlert alloc] init];
        alert.messageText = [NSString stringWithUTF8String:title.c_str()];
        alert.informativeText = [NSString stringWithUTF8String:message.c_str()];
        alert.alertStyle = style;
        for (const auto& button : buttons) {
            [alert addButtonWithTitle:[NSString stringWithUTF8String:button.c_str()]];
        }
        [NSApp activateIgnoringOtherApps:YES];
        NSModalResponse response = [alert runModal];
        return static_cast<int>(response - NSAlertFirstButtonReturn);
    }
}

void OpenPath(const std::string& path) {
    @autoreleasepool {
        NSString* value = [NSString stringWithUTF8String:path.c_str()];
        if (value == nil) return;
        [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:value]];
    }
}

std::string DylibIdentity(const std::string& path) {
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) return std::string();
    char buffer[128];
    std::snprintf(buffer, sizeof(buffer), "%lld:%lld", static_cast<long long>(st.st_size),
                  static_cast<long long>(st.st_mtime));
    return std::string(buffer);
}

bool WaitForHooks(pid_t pid, int timeout_ms) {
    const std::vector<std::string> dirs = {agp::LogDir(), agp::RuntimeDir()};
    const std::string filename = agp::TodayLogName();
    const std::string marker = "pid=" + std::to_string(pid);
    const int iterations = timeout_ms / 100;
    for (int i = 0; i < iterations; ++i) {
        for (const auto& dir : dirs) {
            const std::string content = agp::ReadFile(agp::JoinPath(dir, filename));
            if (content.empty()) continue;
            const size_t pid_pos = content.find(marker);
            if (pid_pos == std::string::npos) continue;
            if (content.find("Network hooks active", pid_pos) != std::string::npos) return true;
        }
        ::usleep(100 * 1000);
    }
    return false;
}

// ---------------------------------------------------------------------------
// CLI helpers
// ---------------------------------------------------------------------------

int RunCli(int argc, char** argv) {
    const std::string command = argv[1];
    agp::Logger::Initialize();

    if (command == "--version" || command == "-v") {
        std::printf("%s\n", AGP_VERSION);
        return 0;
    }

    const std::string config_path = agp::ConfigPath();

    if (command == "--config-get") {
        if (argc < 3) {
            std::fprintf(stderr, "usage: %s --config-get <dotted.key>\n", argv[0]);
            return 2;
        }
        std::string error;
        const std::string value = agp::launcher::ConfigGet(config_path, argv[2], &error);
        if (!error.empty()) {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 1;
        }
        std::printf("%s\n", value.c_str());
        return 0;
    }

    if (command == "--config-set-proxy") {
        if (argc < 5) {
            std::fprintf(stderr, "usage: %s --config-set-proxy <socks5|http> <host> <port>\n", argv[0]);
            return 2;
        }
        const std::string type = argv[2];
        const std::string host = argv[3];
        int port = std::atoi(argv[4]);
        if (type != "socks5" && type != "http") {
            std::fprintf(stderr, "type must be socks5 or http\n");
            return 2;
        }
        if (host.empty() || port <= 0 || port > 65535) {
            std::fprintf(stderr, "invalid host or port\n");
            return 2;
        }
        std::string error;
        if (!agp::launcher::SetProxy(config_path, type, host, port, &error)) {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 1;
        }
        agp::launcher::AppendLog("proxy set to " + type + "://" + host + ":" + std::to_string(port));
        return 0;
    }

    if (command == "--merge-config") {
        if (argc < 4) {
            std::fprintf(stderr, "usage: %s --merge-config <fresh.json> <target.json>\n", argv[0]);
            return 2;
        }
        std::string error;
        if (!agp::launcher::MergeConfig(argv[2], argv[3], &error)) {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 1;
        }
        return 0;
    }

    if (command == "--proxy-url" || command == "--bypass-list" || command == "--no-proxy" ||
        command == "--check") {
        agp::Config& config = agp::Config::Instance();
        if (!config.Load(config_path)) {
            std::fprintf(stderr, "config load failed: %s\n", config_path.c_str());
            return 1;
        }
        if (command == "--proxy-url") {
            std::printf("%s\n", config.ProxyUrl().c_str());
            return 0;
        }
        if (command == "--bypass-list") {
            std::printf("%s\n", agp::launcher::ChromiumBypassList(config).c_str());
            return 0;
        }
        if (command == "--no-proxy") {
            std::printf("%s\n", agp::launcher::BuildNoProxyValue(config).c_str());
            return 0;
        }
        const std::string app = agp::launcher::FindAntigravityApp();
        std::printf("version: %s\n", AGP_VERSION);
        std::printf("antigravity: %s\n", app.empty() ? "(not found)" : app.c_str());
        std::printf("config: %s (%s)\n", config_path.c_str(),
                    agp::FileExists(config_path) ? "ok" : "missing");
        std::printf("dylib: %s (%s)\n", agp::DylibPath().c_str(),
                    agp::FileExists(agp::DylibPath()) ? "ok" : "missing");
        std::printf("proxy: %s\n", config.ProxyUrl().c_str());
        std::printf("proxy_reachable: %s\n",
                    agp::launcher::IsProxyReachable(config.proxy, 800) ? "yes" : "no");
        std::printf("log_dir: %s\n", agp::LogDir().c_str());
        return 0;
    }

    std::fprintf(stderr,
                 "usage: %s [--version|--check|--config-get <key>|--config-set-proxy <type> <host> <port>|"
                 "--merge-config <fresh> <target>|--proxy-url|--bypass-list]\n",
                 argv[0]);
    return 2;
}

// ---------------------------------------------------------------------------
// GUI launch flow
// ---------------------------------------------------------------------------

int RunLauncher(int argc, char** argv) {
    const Language language = DetectLanguage();
    agp::Logger::Initialize();
    agp::launcher::AppendLog("launcher start, pid=" + std::to_string(getpid()));

    const std::string app_path = agp::launcher::FindAntigravityApp();
    if (app_path.empty()) {
        ShowAlert(L(language, "未找到 Antigravity", "Antigravity not found", "Antigravity не найден"),
                  L(language,
                    "请先安装 Antigravity（默认路径 /Applications/Antigravity.app）。安装后重新运行本启动器。",
                    "Please install Antigravity first (expected at /Applications/Antigravity.app), then run this launcher again.",
                    "Сначала установите Antigravity (ожидается /Applications/Antigravity.app), затем снова запустите лаунчер."),
                  {L(language, "确定", "OK", "ОК")}, NSAlertStyleCritical);
        return 1;
    }

    NSString* resource_path = [[NSBundle mainBundle] resourcePath];
    const std::string bundle_resources = resource_path != nil ? [resource_path UTF8String] : std::string();

    std::string dylib_path;
    std::string error;
    if (!agp::launcher::EnsureRuntimeFiles(bundle_resources, &dylib_path, &error)) {
        // Fail-safe: still allow launching without proxy instead of blocking the app.
        const int choice = ShowAlert(
            L(language, "代理组件缺失", "Proxy component missing", "Компонент прокси отсутствует"),
            L(language, std::string("无法安装代理组件：\n").append(error).c_str(),
               std::string("Could not install proxy component:\n").append(error).c_str(),
               std::string("Не удалось установить компонент прокси:\n").append(error).c_str()),
            {L(language, "直接启动（不使用代理）", "Launch without proxy", "Запустить без прокси"),
             L(language, "取消", "Cancel", "Отмена")},
            NSAlertStyleWarning);
        if (choice != 0) return 1;

        std::string exe = agp::launcher::AppExecutable(app_path);
        std::vector<std::string> args = {exe};
        for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
        std::vector<char*> argv_ptrs;
        for (auto& arg : args) argv_ptrs.push_back(arg.data());
        argv_ptrs.push_back(nullptr);
        pid_t pid = 0;
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
        posix_spawnattr_t attr;
        posix_spawnattr_init(&attr);
        posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);
        int rc = posix_spawn(&pid, exe.c_str(), &actions, &attr, argv_ptrs.data(), environ);
        posix_spawnattr_destroy(&attr);
        posix_spawn_file_actions_destroy(&actions);
        return rc == 0 ? 0 : 1;
    }

    const std::string config_path = agp::ConfigPath();
    agp::Config& config = agp::Config::Instance();
    if (!config.Load(config_path)) {
        const int choice = ShowAlert(
            L(language, "配置文件无效", "Invalid configuration", "Некорректная конфигурация"),
            L(language,
              "config.json 无法解析或不存在。Antigravity 将以直连模式启动，不会安装代理 Hook。\n\n"
              "请检查配置后重新启动。",
              "config.json is missing or invalid. Antigravity will start in direct mode without proxy hooks.\n\n"
              "Please fix the configuration and relaunch.",
              "config.json отсутствует или повреждён. Antigravity запустится без прокси.\n\n"
              "Исправьте конфигурацию и перезапустите."),
            {L(language, "直接启动", "Launch directly", "Запустить напрямую"),
             L(language, "打开配置目录", "Open config folder", "Открыть папку конфигурации"),
             L(language, "取消", "Cancel", "Отмена")},
            NSAlertStyleWarning);
        if (choice == 2) return 1;
        if (choice == 1) {
            OpenPath(agp::AppSupportDir());
            return 1;
        }
        // Fall through to a direct launch without the dylib.
        std::vector<std::string> args = {agp::launcher::AppExecutable(app_path)};
        for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
        std::vector<char*> argv_ptrs;
        for (auto& arg : args) argv_ptrs.push_back(arg.data());
        argv_ptrs.push_back(nullptr);
        pid_t pid = 0;
        return posix_spawn(&pid, args[0].c_str(), nullptr, nullptr, argv_ptrs.data(), environ) == 0 ? 0 : 1;
    }

    // Warn, but do not block, when the proxy port is not accepting connections.
    if (config.proxy.port > 0 && !agp::launcher::IsProxyReachable(config.proxy, 800)) {
        const std::string message =
            std::string(L(language, "无法连接代理 ", "Could not connect to ", "Не удалось подключиться к ")) +
            config.ProxyUrl() +
            L(language,
              "。\n\n请确认 Clash / Mihomo 等代理软件已启动且端口正确。仍要继续启动吗？",
              ".\n\nMake sure your proxy client (Clash/Mihomo) is running and the port is correct. Launch anyway?",
              ".\n\nУбедитесь, что прокси-клиент запущен и порт указан верно. Продолжить?");
        const int choice = ShowAlert(
            L(language, "代理端口未响应", "Proxy port not reachable", "Порт прокси недоступен"),
            message,
            {L(language, "仍要启动", "Launch anyway", "Всё равно запустить"),
             L(language, "取消", "Cancel", "Отмена")},
            NSAlertStyleWarning);
        if (choice != 0) return 1;
    }

    // A running instance would swallow the new launch and keep the old
    // (possibly unproxied) environment. Offer a restart.
    NSArray<NSRunningApplication*>* running =
        [NSRunningApplication runningApplicationsWithBundleIdentifier:@"com.google.antigravity"];
    if (running != nil && running.count > 0) {
        NSRunningApplication* instance = running.firstObject;
        const int choice = ShowAlert(
            L(language, "Antigravity 正在运行", "Antigravity is already running", "Antigravity уже запущена"),
            L(language,
              "代理设置只会在应用启动时注入。要让代理生效，需要退出并重新通过本启动器打开。",
              "Proxy settings are injected at launch. To apply them, quit and relaunch through this launcher.",
              "Настройки прокси применяются при запуске. Чтобы применить их, перезапустите приложение через этот лаунчер."),
            {L(language, "退出并重启", "Quit and relaunch", "Выйти и перезапустить"),
             L(language, "仅激活现有窗口", "Activate existing window", "Активировать окно"),
             L(language, "取消", "Cancel", "Отмена")},
            NSAlertStyleInformational);
        if (choice == 2) return 1;
        if (choice == 1) {
            [instance activateWithOptions:NSApplicationActivateIgnoringOtherApps];
            return 0;
        }
        [instance terminate];
        for (int i = 0; i < 50; ++i) {
            if (instance.terminated) break;
            ::usleep(100 * 1000);
        }
        if (!instance.terminated) {
            [instance forceTerminate];
            for (int i = 0; i < 30 && !instance.terminated; ++i) ::usleep(100 * 1000);
        }
    }

    // Build argv: preserve user args, then add Chromium proxy switches.
    const std::string executable = agp::launcher::AppExecutable(app_path);
    std::vector<std::string> arg_storage;
    arg_storage.push_back(executable);
    bool has_proxy_server = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg.rfind("--proxy-server", 0) == 0) has_proxy_server = true;
        arg_storage.push_back(arg);
    }
    if (!has_proxy_server) {
        arg_storage.push_back("--proxy-server=" + agp::launcher::ChromiumProxyServer(config));
        arg_storage.push_back("--proxy-bypass-list=" + agp::launcher::ChromiumBypassList(config));
        // SOCKS5 proxies generally do not carry QUIC; force Chromium to use TCP.
        arg_storage.push_back("--disable-quic");
    }
    std::vector<char*> argv_ptrs;
    for (auto& arg : arg_storage) argv_ptrs.push_back(arg.data());
    argv_ptrs.push_back(nullptr);

    std::vector<std::string> environment =
        agp::launcher::BuildEnvironment(config, dylib_path, config_path);
    std::vector<char*> env_ptrs = agp::launcher::ToCharPointers(environment);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);

    pid_t pid = 0;
    const int rc = posix_spawn(&pid, executable.c_str(), &actions, &attr, argv_ptrs.data(), env_ptrs.data());
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&actions);

    if (rc != 0) {
        ShowAlert(L(language, "启动失败", "Launch failed", "Запуск не удался"),
                  std::string(L(language, "无法启动 Antigravity：", "Failed to launch Antigravity: ",
                                "Не удалось запустить Antigravity: ")) +
                      std::strerror(rc),
                  {L(language, "确定", "OK", "ОК")}, NSAlertStyleCritical);
        return 1;
    }

    agp::launcher::AppendLog("spawned Antigravity pid=" + std::to_string(pid) +
                             " proxy=" + config.ProxyUrl() + " dylib=" + dylib_path);

    const bool hooked = WaitForHooks(pid, 3000);
    if (config.uiLoadNotify != "none") {
        const std::string marker_path = agp::JoinPath(agp::AppSupportDir(), "load-notify.marker");
        const std::string identity = DylibIdentity(dylib_path);
        const std::string previous = agp::FileExists(marker_path) ? agp::ReadFile(marker_path) : std::string();
        const bool already_shown = config.uiLoadNotify == "once" && previous == identity + "\n";

        if (!already_shown) {
            const std::string message =
                hooked ? std::string(L(language,
                                       "代理 Hook 已加载，Antigravity 将通过以下代理访问网络：\n\n",
                                       "Proxy hooks are active. Antigravity traffic now uses:\n\n",
                                       "Хуки прокси активны. Трафик Antigravity идёт через:\n\n")) +
                             config.ProxyUrl() + "\n\n" +
                             agp::LogDir()
                       : std::string(L(language,
                                       "未在日志中确认代理 Hook。应用可能仍会启动，但代理可能未生效。\n\n",
                                       "Could not confirm proxy hooks in the log. The app may start without proxying.\n\n",
                                       "Не удалось подтвердить загрузку хуков. Приложение может работать без прокси.\n\n")) +
                             agp::LogDir();
            const int choice = ShowAlert(
                L(language, "Antigravity Proxy", "Antigravity Proxy", "Antigravity Proxy"), message,
                {L(language, "打开日志", "Open logs", "Открыть журналы"),
                 L(language, "确定", "OK", "ОК")},
                hooked ? NSAlertStyleInformational : NSAlertStyleWarning);
            if (choice == 0) OpenPath(agp::LogDir());
            if (hooked && config.uiLoadNotify == "once") {
                agp::WriteFile(marker_path, identity + "\n", 0644);
            }
        }
    }

    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    @autoreleasepool {
        if (argc > 1) {
            const std::string first = argv[1];
            if (first.rfind("--", 0) == 0) {
                return RunCli(argc, argv);
            }
        }

        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        return RunLauncher(argc, argv);
    }
}
