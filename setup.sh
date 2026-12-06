#!/bin/bash
# Installer for AntigravityProxy.app (macOS).
#
# Commands:
#   ./setup.sh install [--autostart] [--yes]
#   ./setup.sh update [path/to/package.tar.gz]
#   ./setup.sh port
#   ./setup.sh doctor
#   ./setup.sh status
#   ./setup.sh uninstall [--purge] [--yes]
#   ./setup.sh autostart on|off
#
# Without a command, an interactive menu is shown.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
APP_NAME="AntigravityProxy.app"
APP_DEST="$HOME/Applications/$APP_NAME"
APP_LAUNCHER="$APP_DEST/Contents/MacOS/AntigravityProxyLauncher"
SUPPORT_DIR="$HOME/Library/Application Support/AntigravityProxy"
LOG_DIR="$HOME/Library/Logs/AntigravityProxy"
RUNTIME_DIR="/tmp/antigravity-proxy-$(id -u)"
CONFIG_PATH="$SUPPORT_DIR/config.json"
LOCAL_BIN="$HOME/.local/bin"
LAUNCH_AGENT="$HOME/Library/LaunchAgents/com.antigravityproxy.launcher.plist"
GUI_ENV_LABEL="${AGP_GUI_ENV_LABEL:-com.antigravity-proxy.gui-env}"
GUI_ENV_PLIST="$HOME/Library/LaunchAgents/$GUI_ENV_LABEL.plist"
DESKTOP_LINK="$HOME/Desktop/Antigravity Proxy.app"
UPDATE_REPO="${AGP_UPDATE_REPO:-yuaotian/antigravity-proxy}"
UPDATE_ASSET="${AGP_UPDATE_ASSET:-antigravity-proxy-macos-arm64.tar.gz}"

LANG_CODE="${AGP_LANG:-}"
if [ -z "$LANG_CODE" ]; then
    locale_value="${LC_ALL:-${LC_MESSAGES:-${LANG:-}}}"
    case "$locale_value" in
        zh*) LANG_CODE="zh" ;;
        ru*) LANG_CODE="ru" ;;
        *) LANG_CODE="en" ;;
    esac
fi

t() {
    # t <zh> <en> <ru>
    case "$LANG_CODE" in
        zh) printf '%s' "$1" ;;
        ru) printf '%s' "$3" ;;
        *) printf '%s' "$2" ;;
    esac
}

info() { printf '\033[36m%s\033[0m\n' "$*"; }
ok() { printf '\033[32m%s\033[0m\n' "$*"; }
warn() { printf '\033[33m%s\033[0m\n' "$*"; }
err() { printf '\033[31m%s\033[0m\n' "$*" >&2; }

find_source_app() {
    local candidates=(
        "$SCRIPT_DIR/$APP_NAME"
        "$SCRIPT_DIR/build/$APP_NAME"
    )
    local candidate
    for candidate in "${candidates[@]}"; do
        if [ -d "$candidate" ]; then
            printf '%s\n' "$candidate"
            return 0
        fi
    done
    return 1
}

ensure_source_app() {
    local app
    if app="$(find_source_app)"; then
        printf '%s\n' "$app"
        return 0
    fi
    if [ -f "$SCRIPT_DIR/Makefile" ]; then
        info "$(t "正在编译..." "Building..." "Сборка...")"
        (cd "$SCRIPT_DIR" && make app)
        if app="$(find_source_app)"; then
            printf '%s\n' "$app"
            return 0
        fi
    fi
    return 1
}

launcher_version() {
    if [ -x "$APP_LAUNCHER" ]; then
        "$APP_LAUNCHER" --version 2>/dev/null || true
    else
        printf 'unknown\n'
    fi
}

ensure_runtime_dirs() {
    mkdir -p "$HOME/Applications" "$SUPPORT_DIR" "$LOG_DIR" "$RUNTIME_DIR" "$LOCAL_BIN"
    chmod 700 "$RUNTIME_DIR" 2>/dev/null || true
}

install_config() {
    local template="$SCRIPT_DIR/config.json"
    [ -f "$template" ] || template="$APP_DEST/Contents/Resources/config.json"
    if [ ! -f "$CONFIG_PATH" ]; then
        if [ -f "$template" ]; then
            cp "$template" "$CONFIG_PATH"
            ok "$(t "已创建配置: $CONFIG_PATH" "Created config: $CONFIG_PATH" "Создан конфиг: $CONFIG_PATH")"
        fi
        return
    fi
    if [ -f "$template" ] && [ -x "$APP_LAUNCHER" ]; then
        if "$APP_LAUNCHER" --merge-config "$template" "$CONFIG_PATH" >/dev/null 2>&1; then
            ok "$(t "已合并新配置项（保留你的代理端口等设置）" \
                  "Merged new config keys (kept your proxy settings)" \
                  "Новые ключи объединены (настройки прокси сохранены)")"
        else
            warn "$(t "配置合并失败，已保留原配置文件" "Config merge failed; keeping the existing file" "Не удалось объединить конфиг; старый файл сохранён")"
        fi
    fi
}

install_copy_file() {
    local source="$1"
    local target="$2"
    cp "$source" "$target"
    chmod 0755 "$target"
}

install_cli() {
    local scripts_dir="$SCRIPT_DIR/scripts"
    if [ ! -d "$scripts_dir" ]; then
        warn "$(t "未找到 scripts/，跳过命令行工具安装" "scripts/ not found; skipping CLI tools" "scripts/ не найден; CLI пропущен")"
        return
    fi
    install_copy_file "$scripts_dir/proxy-env.sh" "$LOCAL_BIN/antigravity-proxy-env.sh"
    install_copy_file "$scripts_dir/agy-proxy" "$LOCAL_BIN/agy-proxy"
    install_copy_file "$scripts_dir/gui-proxy-env.sh" "$LOCAL_BIN/gui-proxy-env.sh"
    install_copy_file "$scripts_dir/agp-run" "$LOCAL_BIN/agp-run"
    install_copy_file "$scripts_dir/agp-status" "$LOCAL_BIN/agp-status"
    install_copy_file "$scripts_dir/agp-diagnose" "$LOCAL_BIN/agp-diagnose"
    ok "$(t "命令行工具已安装: agy-proxy / gui-proxy-env / agp-run / agp-status / agp-diagnose" \
          "CLI tools installed: agy-proxy / gui-proxy-env / agp-run / agp-status / agp-diagnose" \
          "CLI установлены: agy-proxy / gui-proxy-env / agp-run / agp-status / agp-diagnose")"
    case ":$PATH:" in
        *":$LOCAL_BIN:"*) ;;
        *)
            warn "$(t "提示: $LOCAL_BIN 不在 PATH 中，请把下面一行加入 ~/.zshrc:" \
                  "Note: $LOCAL_BIN is not in PATH. Add this line to ~/.zshrc:" \
                  "Примечание: $LOCAL_BIN отсутствует в PATH. Добавьте строку в ~/.zshrc:")"
            printf '  export PATH="%s:$PATH"\n' "$LOCAL_BIN"
            ;;
    esac
}

create_desktop_link() {
    if [ -d "$HOME/Desktop" ]; then
        rm -f "$DESKTOP_LINK"
        ln -s "$APP_DEST" "$DESKTOP_LINK"
        ok "$(t "已创建桌面快捷方式" "Desktop shortcut created" "Ярлык на рабочем столе создан")"
    fi
}

install_autostart() {
    mkdir -p "$(dirname "$LAUNCH_AGENT")"
    cat > "$LAUNCH_AGENT" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>Label</key><string>com.antigravityproxy.launcher</string>
    <key>ProgramArguments</key>
    <array>
        <string>/usr/bin/open</string>
        <string>-a</string>
        <string>$APP_DEST</string>
    </array>
    <key>RunAtLoad</key><true/>
    <key>ProcessType</key><string>Interactive</string>
</dict>
</plist>
EOF
    launchctl unload "$LAUNCH_AGENT" >/dev/null 2>&1 || true
    launchctl load "$LAUNCH_AGENT" >/dev/null 2>&1 || true
    ok "$(t "已开启开机自启（登录时通过代理启动 Antigravity）" \
          "Login autostart enabled" "Автозапуск при входе включён")"
}

remove_autostart() {
    if [ -f "$LAUNCH_AGENT" ]; then
        launchctl unload "$LAUNCH_AGENT" >/dev/null 2>&1 || true
        rm -f "$LAUNCH_AGENT"
        ok "$(t "已关闭开机自启" "Login autostart disabled" "Автозапуск отключён")"
    else
        info "$(t "开机自启未启用" "Autostart is not enabled" "Автозапуск не включён")"
    fi
}

install_app_bundle() {
    # Atomically replace the installed bundle. The previous bundle is kept as
    # <dest>.previous until the new launcher passes a --version smoke test, so
    # a corrupt package or a full disk cannot leave the user without a launcher.
    local source="$1"
    local dest="$2"
    local previous="${dest}.previous"
    local had_previous=0

    if [ -e "$dest" ]; then
        had_previous=1
        rm -rf "$previous"
        mv "$dest" "$previous"
    fi

    if ! ditto "$source" "$dest"; then
        rm -rf "$dest"
        [ "$had_previous" -eq 1 ] && mv "$previous" "$dest"
        return 1
    fi

    if [ ! -x "$dest/Contents/MacOS/AntigravityProxyLauncher" ] ||
       ! "$dest/Contents/MacOS/AntigravityProxyLauncher" --version >/dev/null 2>&1; then
        rm -rf "$dest"
        [ "$had_previous" -eq 1 ] && mv "$previous" "$dest"
        return 1
    fi

    rm -rf "$previous"
    return 0
}

cmd_install() {
    local autostart=0
    local shell_hook=0
    local yes=0
    local arg
    for arg in "$@"; do
        case "$arg" in
            --autostart) autostart=1 ;;
            --shell-hook) shell_hook=1 ;;
            --yes|-y) yes=1 ;;
        esac
    done

    info "$(t "安装 Antigravity-Proxy (macOS)" "Installing Antigravity-Proxy (macOS)" "Установка Antigravity-Proxy (macOS)")"

    if [ ! -d "/Applications/Antigravity.app" ] && [ ! -d "$HOME/Applications/Antigravity.app" ]; then
        err "$(t "未找到 Antigravity.app，请先安装 Antigravity。" \
              "Antigravity.app not found. Please install Antigravity first." \
              "Antigravity.app не найден. Сначала установите Antigravity.")"
        return 1
    fi

    local source_app
    if ! source_app="$(ensure_source_app)"; then
        err "$(t "找不到 $APP_NAME。请在发布包目录或源码根目录运行本脚本。" \
              "Cannot find $APP_NAME. Run this script from the release or source root." \
              "Не найден $APP_NAME. Запустите скрипт из каталога релиза или исходников.")"
        return 1
    fi

    ensure_runtime_dirs

    if [ -e "$APP_DEST" ]; then
        if [ "$yes" -ne 1 ]; then
            printf '%s' "$(t "覆盖已安装的启动器？[y/N] " "Overwrite the installed launcher? [y/N] " "Перезаписать установленный лаунчер? [y/N] ")"
            read -r answer
            case "$answer" in
                y|Y|yes|YES) ;;
                *) info "$(t "已取消" "Cancelled" "Отменено")"; return 0 ;;
            esac
        fi
    fi

    if ! install_app_bundle "$source_app" "$APP_DEST"; then
        err "$(t "安装失败，已保留/恢复原版本。" \
              "Install failed; the previous version was kept/restored." \
              "Установка не удалась; предыдущая версия сохранена/восстановлена.")"
        return 1
    fi
    # A downloaded/ad-hoc signed app may carry a quarantine flag; remove it so
    # Gatekeeper does not block the locally installed copy.
    xattr -dr com.apple.quarantine "$APP_DEST" >/dev/null 2>&1 || true
    ok "$(t "已安装到 $APP_DEST" "Installed to $APP_DEST" "Установлено в $APP_DEST")"

    # The launcher also self-heals these files at every start; installing them
    # now makes the first run deterministic.
    if [ -f "$APP_DEST/Contents/Resources/libantigravity_proxy.dylib" ]; then
        cp "$APP_DEST/Contents/Resources/libantigravity_proxy.dylib" "$SUPPORT_DIR/libantigravity_proxy.dylib"
        chmod 0755 "$SUPPORT_DIR/libantigravity_proxy.dylib"
        codesign --force --sign - --timestamp=none "$SUPPORT_DIR/libantigravity_proxy.dylib" >/dev/null 2>&1 || true
    fi

    install_config
    install_cli
    create_desktop_link
    [ "$autostart" -eq 1 ] && install_autostart
    [ "$shell_hook" -eq 1 ] && cmd_shell_hook on

    echo
    "$APP_LAUNCHER" --check || true
    echo
    ok "$(t "安装完成。双击“Antigravity Proxy”即可带代理启动 Antigravity。" \
          "Installation complete. Open “Antigravity Proxy” to launch Antigravity through the proxy." \
          "Установка завершена. Откройте “Antigravity Proxy” для запуска Antigravity через прокси.")"
    echo "  $(t "桌面端" "Desktop" "Графический интерфейс"): $DESKTOP_LINK"
    echo "  $(t "命令行" "CLI" "CLI"):     agy-proxy --agp-status"
    echo "  $(t "配置" "Config" "Конфиг"):    $CONFIG_PATH"
    echo
    if [ "$yes" -ne 1 ]; then
        printf '%s' "$(t "现在启动 Antigravity？[Y/n] " "Launch Antigravity now? [Y/n] " "Запустить Antigravity сейчас? [Y/n] ")"
        read -r launch_answer
        case "$launch_answer" in
            n|N|no|NO) ;;
            *) open "$APP_DEST" ;;
        esac
    fi
}

cmd_port() {
    if [ ! -x "$APP_LAUNCHER" ]; then
        err "$(t "请先安装: ./setup.sh install" "Install first: ./setup.sh install" "Сначала установите: ./setup.sh install")"
        return 1
    fi
    local current_type current_host current_port
    current_type="$("$APP_LAUNCHER" --config-get proxy.type 2>/dev/null || echo socks5)"
    current_host="$("$APP_LAUNCHER" --config-get proxy.host 2>/dev/null || echo 127.0.0.1)"
    current_port="$("$APP_LAUNCHER" --config-get proxy.port 2>/dev/null || echo 7890)"

    info "$(t "当前代理" "Current proxy" "Текущий прокси"): $current_type://$current_host:$current_port"
    printf '%s' "$(t "代理类型 [socks5/http] ($current_type): " "Proxy type [socks5/http] ($current_type): " "Тип прокси [socks5/http] ($current_type): ")"
    read -r input_type
    input_type="${input_type:-$current_type}"
    printf '%s' "$(t "地址 ($current_host): " "Host ($current_host): " "Хост ($current_host): ")"
    read -r input_host
    input_host="${input_host:-$current_host}"
    printf '%s' "$(t "端口 ($current_port): " "Port ($current_port): " "Порт ($current_port): ")"
    read -r input_port
    input_port="${input_port:-$current_port}"

    case "$input_type" in
        socks5|http) ;;
        *) err "$(t "类型必须是 socks5 或 http" "Type must be socks5 or http" "Тип должен быть socks5 или http")"; return 1 ;;
    esac
    case "$input_port" in
        ''|*[!0-9]*) err "$(t "端口必须是数字" "Port must be numeric" "Порт должен быть числом")"; return 1 ;;
    esac
    if [ "$input_port" -lt 1 ] || [ "$input_port" -gt 65535 ]; then
        err "$(t "端口超出范围" "Port out of range" "Порт вне диапазона")"
        return 1
    fi

    "$APP_LAUNCHER" --config-set-proxy "$input_type" "$input_host" "$input_port"
    ok "$(t "已更新: $input_type://$input_host:$input_port" \
          "Updated: $input_type://$input_host:$input_port" \
          "Обновлено: $input_type://$input_host:$input_port")"
    if ! /usr/bin/nc -z -w 1 "$input_host" "$input_port" >/dev/null 2>&1; then
        warn "$(t "该端口当前没有监听，请确认代理软件已启动。" \
              "Nothing is listening on this port. Make sure your proxy client is running." \
              "Порт не прослушивается. Убедитесь, что прокси-клиент запущен.")"
    fi
    local rc_file
    rc_file="$(rc_file_for_shell)"
    if grep -q "# >>> antigravity-proxy >>>" "$rc_file" 2>/dev/null; then
        cmd_shell_hook on >/dev/null
        info "$(t "已同步更新 shell 环境中的代理地址" \
              "Updated the proxy address in the shell environment" \
              "Адрес прокси в окружении оболочки обновлён")"
    fi
}

cmd_doctor() {
    info "$(t "诊断" "Diagnostics" "Диагностика")"
    echo "version:    $(launcher_version)"
    echo "app:        $([ -d "$APP_DEST" ] && echo "$APP_DEST" || echo "(not installed)")"
    echo "config:     $CONFIG_PATH"
    echo "dylib:      $SUPPORT_DIR/libantigravity_proxy.dylib"
    echo
    if [ -x "$APP_LAUNCHER" ]; then
        "$APP_LAUNCHER" --check || true
        echo
        if codesign -v "$APP_LAUNCHER" >/dev/null 2>&1; then
            ok "$(t "启动器签名正常" "Launcher signature OK" "Подпись лаунчера в порядке")"
        else
            warn "$(t "启动器签名校验失败" "Launcher signature check failed" "Проверка подписи лаунчера не удалась")"
        fi
        if [ -f "$SUPPORT_DIR/libantigravity_proxy.dylib" ] &&
           codesign -v "$SUPPORT_DIR/libantigravity_proxy.dylib" >/dev/null 2>&1; then
            ok "$(t "注入库签名正常" "Dylib signature OK" "Подпись dylib в порядке")"
        else
            warn "$(t "注入库缺失或签名异常" "Dylib missing or signature invalid" "dylib отсутствует или подпись неверна")"
        fi
    else
        warn "$(t "启动器未安装" "Launcher not installed" "Лаунчер не установлен")"
    fi
    if command -v agy >/dev/null 2>&1 || [ -x "$HOME/.local/bin/agy" ]; then
        ok "$(t "Antigravity CLI (agy) 已找到" "Antigravity CLI (agy) found" "Antigravity CLI (agy) найден")"
    else
        warn "$(t "未找到 agy（CLI 可选）" "agy not found (CLI is optional)" "agy не найден (CLI опционален)")"
    fi

    local diagnose_bin="" diag_lang="zh"
    for candidate in "$LOCAL_BIN/agp-diagnose" "$SCRIPT_DIR/scripts/agp-diagnose"; do
        if [ -x "$candidate" ]; then diagnose_bin="$candidate"; break; fi
    done
    case "$LANG_CODE" in
        en|ru) diag_lang="en" ;;
        *) diag_lang="zh" ;;
    esac
    if [ -n "$diagnose_bin" ]; then
        echo
        info "$(t "地区/账号资格诊断" "Region / account eligibility" "Проверка региона и аккаунта")"
        AGP_LANG="$diag_lang" AGP_CONFIG_PATH="$CONFIG_PATH" "$diagnose_bin" || true
    fi
    echo
    echo "$(t "日志目录:" "Log directory:" "Каталог журналов:"): $LOG_DIR"
    local latest
    latest="$(ls -t "$LOG_DIR"/proxy-*.log 2>/dev/null | head -1 || true)"
    if [ -n "$latest" ]; then
        tail -15 "$latest" || true
    else
        info "$(t "暂无日志" "No logs yet" "Журналов пока нет")"
    fi
}

cmd_status() {
    if [ -x "$APP_LAUNCHER" ]; then
        "$APP_LAUNCHER" --check
    else
        err "$(t "未安装" "Not installed" "Не установлено")"
        return 1
    fi
    local running
    running="$(pgrep -f '/Applications/Antigravity.app/Contents/MacOS/Antigravity' | head -1 || true)"
    if [ -n "$running" ]; then
        info "$(t "Antigravity 正在运行 (pid=$running)" "Antigravity is running (pid=$running)" "Antigravity запущен (pid=$running)")"
    else
        info "$(t "Antigravity 未运行" "Antigravity is not running" "Antigravity не запущен")"
    fi
}

cmd_uninstall() {
    local purge=0
    local yes=0
    local arg
    for arg in "$@"; do
        case "$arg" in
            --purge) purge=1 ;;
            --yes|-y) yes=1 ;;
        esac
    done
    if [ "$yes" -ne 1 ]; then
        printf '%s' "$(t "确认卸载 Antigravity-Proxy？[y/N] " "Uninstall Antigravity-Proxy? [y/N] " "Удалить Antigravity-Proxy? [y/N] ")"
        read -r answer
        case "$answer" in
            y|Y|yes|YES) ;;
            *) info "$(t "已取消" "Cancelled" "Отменено")"; return 0 ;;
        esac
    fi
    if [ -x "$LOCAL_BIN/gui-proxy-env.sh" ]; then
        "$LOCAL_BIN/gui-proxy-env.sh" uninstall >/dev/null 2>&1 || true
    fi
    remove_autostart
    rm -rf "$APP_DEST"
    rm -f "$DESKTOP_LINK"
    rm -f "$LOCAL_BIN/agy-proxy" "$LOCAL_BIN/gui-proxy-env.sh" "$LOCAL_BIN/agp-run" "$LOCAL_BIN/agp-status" "$LOCAL_BIN/agp-diagnose" "$LOCAL_BIN/antigravity-proxy-env.sh"
    ok "$(t "已卸载应用与命令行工具" "Application and CLI tools removed" "Приложение и CLI удалены")"
    if [ "$purge" -eq 1 ]; then
        rm -rf "$SUPPORT_DIR" "$LOG_DIR" "$RUNTIME_DIR"
        ok "$(t "已删除配置与日志" "Config and logs removed" "Конфиг и журналы удалены")"
    else
        info "$(t "配置与日志已保留: $SUPPORT_DIR" "Config and logs kept: $SUPPORT_DIR" "Конфиг и журналы сохранены: $SUPPORT_DIR")"
    fi
}

download_latest_package() {
    local tmp_dir="$1"
    local api_url="https://api.github.com/repos/$UPDATE_REPO/releases/latest"
    local package_url="${AGP_UPDATE_URL:-}"

    if [ -z "$package_url" ]; then
        info "$(t "正在查询最新版本..." "Checking latest release..." "Проверка последнего релиза...")" >&2
        local release_json
        if ! release_json="$(curl -fsSL --max-time 20 "$api_url" 2>/dev/null)"; then
            err "$(t "无法访问 GitHub API（请确认代理可用）" \
                  "Cannot reach GitHub API (check the proxy)" \
                  "Не удалось обратиться к GitHub API (проверьте прокси)")"
            return 1
        fi
        package_url="$(printf '%s' "$release_json" |
            grep -o '"browser_download_url"[[:space:]]*:[[:space:]]*"[^"]*"' |
            sed 's/.*"\(https[^"]*\)"/\1/' |
            grep "$UPDATE_ASSET" | head -1 || true)"
        if [ -z "$package_url" ]; then
            warn "$(t "最新 Release 中没有 macOS 包 ($UPDATE_ASSET)。" \
                  "The latest release has no macOS asset ($UPDATE_ASSET)." \
                  "В последнем релизе нет macOS-пакета ($UPDATE_ASSET).")" >&2
            return 1
        fi
    fi

    info "$(t "下载: $package_url" "Downloading: $package_url" "Скачивание: $package_url")" >&2
    local package="$tmp_dir/package.tar.gz"
    if ! curl -fL --max-time 300 -o "$package" "$package_url"; then
        err "$(t "下载失败" "Download failed" "Скачивание не удалось")"
        return 1
    fi
    printf '%s\n' "$package"
}

cmd_update() {
    local source="${1:-}"
    # Use the configured proxy for the GitHub API / download, so the update
    # works in the same network environments the product targets.
    if [ -f "$SCRIPT_DIR/scripts/proxy-env.sh" ]; then
        AGP_REPO_ROOT="$SCRIPT_DIR"
        # shellcheck source=scripts/proxy-env.sh
        source "$SCRIPT_DIR/scripts/proxy-env.sh"
        agp_export_proxy_env >/dev/null 2>&1 || true
    fi
    local tmp_dir
    tmp_dir="$(mktemp -d "${TMPDIR:-/tmp}/agp-update.XXXXXX")"
    trap 'rm -rf "${tmp_dir:-}"' RETURN

    if [ -z "$source" ]; then
        source="$(download_latest_package "$tmp_dir")" || return 1
    fi

    info "$(t "解压更新包..." "Extracting package..." "Распаковка пакета...")"
    local extract_dir="$tmp_dir/extract"
    mkdir -p "$extract_dir"
    tar -xzf "$source" -C "$extract_dir" 2>/dev/null || {
        err "$(t "更新包格式无效（需要 .tar.gz）" "Invalid package (expected .tar.gz)" "Неверный формат пакета (.tar.gz)")"
        return 1
    }

    local package_root
    package_root="$(find "$extract_dir" -maxdepth 2 -name "$APP_NAME" -type d | head -1)"
    if [ -z "$package_root" ]; then
        err "$(t "更新包中未找到 $APP_NAME" "No $APP_NAME in the package" "В пакете нет $APP_NAME")"
        return 1
    fi
    package_root="$(dirname "$package_root")"

    local new_launcher="$package_root/$APP_NAME/Contents/MacOS/AntigravityProxyLauncher"
    local new_version="unknown"
    [ -x "$new_launcher" ] && new_version="$("$new_launcher" --version 2>/dev/null || echo unknown)"
    local old_version
    old_version="$(launcher_version)"

    info "$(t "当前版本: $old_version -> 新版本: $new_version" \
          "Current: $old_version -> New: $new_version" \
          "Текущая: $old_version -> Новая: $new_version")"

    # Preserve user config, including a custom proxy port (PR #148 behaviour).
    local backup_config=""
    if [ -f "$CONFIG_PATH" ]; then
        backup_config="$tmp_dir/config.backup.json"
        cp "$CONFIG_PATH" "$backup_config"
    fi

    mkdir -p "$HOME/Applications"
    if ! install_app_bundle "$package_root/$APP_NAME" "$APP_DEST"; then
        err "$(t "更新失败，已自动回滚到旧版本。" \
              "Update failed; automatically rolled back to the previous version." \
              "Обновление не удалось; выполнен откат к предыдущей версии.")"
        return 1
    fi
    xattr -dr com.apple.quarantine "$APP_DEST" >/dev/null 2>&1 || true
    ensure_runtime_dirs
    cp "$APP_DEST/Contents/Resources/libantigravity_proxy.dylib" "$SUPPORT_DIR/libantigravity_proxy.dylib"
    chmod 0755 "$SUPPORT_DIR/libantigravity_proxy.dylib"

    if [ -n "$backup_config" ]; then
        if [ -f "$package_root/config.json" ] && [ -x "$APP_LAUNCHER" ]; then
            "$APP_LAUNCHER" --merge-config "$package_root/config.json" "$backup_config" >/dev/null 2>&1 || true
        fi
        cp "$backup_config" "$CONFIG_PATH"
        cp "$backup_config" "$CONFIG_PATH.bak"
        ok "$(t "已保留原有配置（含自定义端口）" \
              "Existing config preserved (including custom port)" \
              "Прежний конфиг сохранён (включая порт)")"
    fi
    if [ -f "$package_root/config.json" ] && [ ! -f "$CONFIG_PATH" ]; then
        cp "$package_root/config.json" "$CONFIG_PATH"
    fi
    if [ -d "$package_root/scripts" ]; then
        cp "$package_root/scripts/proxy-env.sh" "$LOCAL_BIN/antigravity-proxy-env.sh" 2>/dev/null || true
        cp "$package_root/scripts/agy-proxy" "$LOCAL_BIN/agy-proxy" 2>/dev/null || true
        cp "$package_root/scripts/agp-run" "$LOCAL_BIN/agp-run" 2>/dev/null || true
        cp "$package_root/scripts/agp-status" "$LOCAL_BIN/agp-status" 2>/dev/null || true
        cp "$package_root/scripts/agp-diagnose" "$LOCAL_BIN/agp-diagnose" 2>/dev/null || true
        cp "$package_root/scripts/gui-proxy-env.sh" "$LOCAL_BIN/gui-proxy-env.sh" 2>/dev/null || true
        chmod 0755 "$LOCAL_BIN"/agy-proxy "$LOCAL_BIN"/gui-proxy-env.sh "$LOCAL_BIN"/agp-run "$LOCAL_BIN"/agp-status "$LOCAL_BIN"/agp-diagnose 2>/dev/null || true
    fi

    ok "$(t "更新完成: $new_version" "Update complete: $new_version" "Обновление завершено: $new_version")"
    "$APP_LAUNCHER" --check || true
}

rc_file_for_shell() {
    case "${SHELL:-/bin/zsh}" in
        */bash) printf '%s\n' "$HOME/.bash_profile" ;;
        *) printf '%s\n' "$HOME/.zshrc" ;;
    esac
}

env_file_for_shell() {
    case "${SHELL:-/bin/zsh}" in
        */bash) printf '%s\n' "$HOME/.bash_profile" ;;
        *) printf '%s\n' "$HOME/.zshenv" ;;
    esac
}

remove_shell_hook_block() {
    local rc_file="$1"
    local begin="# >>> antigravity-proxy >>>"
    local end="# <<< antigravity-proxy <<<"
    [ -f "$rc_file" ] || return 0
    awk -v b="$begin" -v e="$end" '
        $0 == b { skip = 1; next }
        $0 == e { skip = 0; next }
        skip != 1 { print }
    ' "$rc_file" > "$rc_file.agp.tmp"
    mv "$rc_file.agp.tmp" "$rc_file"
}

cmd_shell_hook() {
    local action="${1:-status}"
    local rc_file env_file
    rc_file="$(rc_file_for_shell)"
    env_file="$(env_file_for_shell)"
    local begin="# >>> antigravity-proxy >>>"
    local end="# <<< antigravity-proxy <<<"
    local env_begin="# >>> antigravity-proxy env >>>"
    local env_end="# <<< antigravity-proxy env <<<"

    remove_managed_block() {
        local file="$1" b="$2" e="$3"
        [ -f "$file" ] || return 0
        awk -v b="$b" -v e="$e" '
            $0 == b { skip = 1; next }
            $0 == e { skip = 0; next }
            skip != 1 { print }
        ' "$file" > "$file.agp.tmp"
        mv "$file.agp.tmp" "$file"
    }

    case "$action" in
        on)
            if [ ! -x "$LOCAL_BIN/agy-proxy" ]; then
                err "$(t "请先安装: ./setup.sh install" "Install first: ./setup.sh install" "Сначала установите: ./setup.sh install")"
                return 1
            fi
            local real_agy
            real_agy="$(command -v agy 2>/dev/null || true)"
            case "$real_agy" in
                /*) ;;
                *) real_agy="$HOME/.local/bin/agy" ;;
            esac
            local proxy_url="" no_proxy=""
            if [ -x "$APP_LAUNCHER" ]; then
                proxy_url="$(AGP_CONFIG_PATH="$CONFIG_PATH" "$APP_LAUNCHER" --proxy-url 2>/dev/null || true)"
                no_proxy="$(AGP_CONFIG_PATH="$CONFIG_PATH" "$APP_LAUNCHER" --no-proxy 2>/dev/null || true)"
            fi
            [ -n "$proxy_url" ] || proxy_url="socks5://127.0.0.1:7890"
            [ -n "$no_proxy" ] || no_proxy="127.0.0.1,localhost,::1,*.local,.local"

            touch "$rc_file" "$env_file"
            remove_managed_block "$rc_file" "$begin" "$end"
            remove_managed_block "$env_file" "$env_begin" "$env_end"
            # The function belongs in the interactive rc file; the exports go
            # to ~/.zshenv so login/non-interactive shells (and Orca's shell
            # environment capture) see them too.
            cat >> "$rc_file" <<EOF
$begin
# Route Antigravity CLI (agy) through the configured proxy automatically.
agy() {
    AGP_AGY="\${AGP_AGY:-$real_agy}" command agy-proxy "\$@"
}
$end
EOF
            cat >> "$env_file" <<EOF
$env_begin
# Proxy environment for Orca's native Antigravity chat and Go-based agents.
# macOS system proxy settings are not visible to these programs.
export HTTPS_PROXY='$proxy_url'
export HTTP_PROXY='$proxy_url'
export ALL_PROXY='$proxy_url'
export https_proxy='$proxy_url'
export http_proxy='$proxy_url'
export all_proxy='$proxy_url'
export NO_PROXY='$no_proxy'
export no_proxy='$no_proxy'
$env_end
EOF
            ok "$(t "已启用 agy 自动代理与代理环境变量（$rc_file / $env_file）" \
                  "agy auto-proxy and proxy env enabled ($rc_file / $env_file)" \
                  "Автопрокси agy и переменные окружения включены ($rc_file / $env_file)")"
            info "$(t "请执行 'source $env_file' 或打开新终端生效。" \
                  "Run 'source $env_file' or open a new terminal." \
                  "Выполните 'source $env_file' или откройте новый терминал.")"
            ;;
        off)
            remove_managed_block "$rc_file" "$begin" "$end"
            remove_managed_block "$env_file" "$env_begin" "$env_end"
            ok "$(t "已关闭 agy 自动代理与代理环境变量" \
                  "agy auto-proxy and proxy env disabled" \
                  "Автопрокси agy и переменные окружения отключены")"
            ;;
        status)
            local enabled=0
            grep -q "$begin" "$rc_file" 2>/dev/null && enabled=1
            grep -q "$env_begin" "$env_file" 2>/dev/null && enabled=1
            if [ "$enabled" -eq 1 ]; then
                info "$(t "agy 自动代理/环境变量: 已启用" \
                      "agy auto-proxy / env: enabled" \
                      "Автопрокси agy / env: включён")"
            else
                info "$(t "agy 自动代理/环境变量: 未启用" \
                      "agy auto-proxy / env: disabled" \
                      "Автопрокси agy / env: отключён")"
            fi
            ;;
        *)
            err "$(t "用法: ./setup.sh shell-hook on|off|status" \
                  "Usage: ./setup.sh shell-hook on|off|status" \
                  "Использование: ./setup.sh shell-hook on|off|status")"
            return 2
            ;;
    esac
}

cmd_gui_env() {
    local script="$LOCAL_BIN/gui-proxy-env.sh"
    if [ ! -x "$script" ]; then
        if [ -x "$SCRIPT_DIR/scripts/gui-proxy-env.sh" ]; then
            script="$SCRIPT_DIR/scripts/gui-proxy-env.sh"
        else
            err "$(t "请先安装: ./setup.sh install" "Install first: ./setup.sh install" "Сначала установите: ./setup.sh install")"
            return 1
        fi
    fi
    "$script" "$@"
}

cmd_autostart() {
    case "${1:-}" in
        on) install_autostart ;;
        off) remove_autostart ;;
        *)
            if [ -f "$LAUNCH_AGENT" ]; then
                info "$(t "开机自启: 已开启" "Autostart: enabled" "Автозапуск: включён")"
            else
                info "$(t "开机自启: 未开启" "Autostart: disabled" "Автозапуск: отключён")"
            fi
            ;;
    esac
}

show_menu() {
    echo
    info "$(t "Antigravity-Proxy (macOS) 版本 $(launcher_version)" \
          "Antigravity-Proxy (macOS) version $(launcher_version)" \
          "Antigravity-Proxy (macOS) версия $(launcher_version)")"
    echo "  1) $(t "安装 / 修复" "Install / repair" "Установить / исправить")"
    echo "  2) $(t "检查并更新" "Check for updates" "Проверить обновления")"
    echo "  3) $(t "修改代理端口" "Change proxy port" "Изменить порт прокси")"
    echo "  4) $(t "运行诊断" "Run diagnostics" "Диагностика")"
    echo "  5) $(t "查看状态" "Show status" "Статус")"
    echo "  6) $(t "开机自启 开/关" "Toggle login autostart" "Автозапуск вкл/выкл")"
    echo "  7) $(t "agy 自动代理 开/关" "Toggle agy auto-proxy" "Автопрокси agy вкл/выкл")"
    echo "  8) $(t "卸载" "Uninstall" "Удалить")"
    echo "  9) $(t "桌面端 GUI 代理环境 开/关" "Toggle GUI proxy environment" "Прокси-среда GUI вкл/выкл")"
    echo "  L) $(t "切换语言" "Switch language" "Сменить язык")"
    echo "  Q) $(t "退出" "Quit" "Выход")"
}

interactive_menu() {
    while true; do
        show_menu
        printf '%s' "$(t "请选择: " "Select: " "Выбор: ")"
        read -r choice
        case "$choice" in
            1) cmd_install ;;
            2) cmd_update ;;
            3) cmd_port ;;
            4) cmd_doctor ;;
            5) cmd_status ;;
            6)
                if [ -f "$LAUNCH_AGENT" ]; then cmd_autostart off; else cmd_autostart on; fi
                ;;
            7)
                local rc_file
                rc_file="$(rc_file_for_shell)"
                if grep -q "# >>> antigravity-proxy >>>" "$rc_file" 2>/dev/null; then
                    cmd_shell_hook off
                else
                    cmd_shell_hook on
                fi
                ;;
            8) cmd_uninstall ;;
            9)
                if [ -f "$GUI_ENV_PLIST" ]; then
                    cmd_gui_env uninstall
                else
                    cmd_gui_env install
                fi
                ;;
            l|L)
                case "$LANG_CODE" in
                    zh) LANG_CODE=en ;;
                    en) LANG_CODE=ru ;;
                    *) LANG_CODE=zh ;;
                esac
                ;;
            q|Q) break ;;
            *) warn "$(t "无效选项" "Invalid option" "Неверный выбор")" ;;
        esac
    done
}

usage() {
    cat <<EOF
$(t "用法: ./setup.sh <命令>" "Usage: ./setup.sh <command>" "Использование: ./setup.sh <команда>")

  install [--autostart] [--shell-hook] [--yes]
                                  $(t "安装/修复（--shell-hook 同时启用 agy/Orca 代理环境）" \
                                        "Install/repair (--shell-hook enables agy/Orca proxy env)" \
                                        "Установить/исправить (--shell-hook включает прокси для agy/Orca)")
  update [package.tar.gz]         $(t "检查并更新（保留代理端口）" "Check for updates (keeps proxy port)" "Обновить (порт сохраняется)")
  port                            $(t "修改代理地址/端口" "Change proxy host/port" "Изменить хост/порт прокси")
  doctor                          $(t "诊断" "Diagnostics" "Диагностика")
  status                          $(t "查看状态" "Show status" "Статус")
  autostart on|off                $(t "开机自启" "Login autostart" "Автозапуск")
  shell-hook on|off|status        $(t "让 agy 自动走代理" "Make agy use the proxy automatically" "Автопрокси для agy")
  gui-env on|off|status           $(t "桌面端 GUI 代理环境（LaunchAgent）" "GUI proxy environment for Dock apps (LaunchAgent)" "Прокси-среда GUI (LaunchAgent)")
  uninstall [--purge] [--yes]     $(t "卸载" "Uninstall" "Удалить")

$(t "不带参数运行会进入交互式菜单。" "Run without arguments for the interactive menu." "Без аргументов открывается меню.")
EOF
}

main() {
    if [ "$#" -eq 0 ]; then
        interactive_menu
        return
    fi
    local command="$1"
    shift
    case "$command" in
        install) cmd_install "$@" ;;
        update) cmd_update "$@" ;;
        port) cmd_port "$@" ;;
        doctor) cmd_doctor "$@" ;;
        status) cmd_status "$@" ;;
        autostart) cmd_autostart "$@" ;;
        shell-hook) cmd_shell_hook "$@" ;;
        gui-env) cmd_gui_env "$@" ;;
        uninstall) cmd_uninstall "$@" ;;
        help|--help|-h) usage ;;
        *) usage; return 2 ;;
    esac
}

main "$@"
