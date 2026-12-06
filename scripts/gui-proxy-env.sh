#!/bin/bash
# Install a macOS LaunchAgent that exports proxy environment variables into the
# launchd GUI session, so apps launched from Dock/Finder inherit them.
#
# Usage:
#   gui-proxy-env.sh install [proxy-url]
#   gui-proxy-env.sh uninstall
#   gui-proxy-env.sh status
#
# The proxy URL is resolved from the Antigravity-Proxy config/launcher when
# available; otherwise $AGP_GUI_ENV_URL, then $AGP_PROXY_URL, then the default
# socks5://127.0.0.1:7890.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [ -f "$SCRIPT_DIR/proxy-env.sh" ]; then
    # shellcheck source=proxy-env.sh
    source "$SCRIPT_DIR/proxy-env.sh"
elif [ -f "$SCRIPT_DIR/antigravity-proxy-env.sh" ]; then
    # shellcheck source=antigravity-proxy-env.sh
    source "$SCRIPT_DIR/antigravity-proxy-env.sh"
fi

LABEL="${AGP_GUI_ENV_LABEL:-com.antigravity-proxy.gui-env}"
PLIST="$HOME/Library/LaunchAgents/$LABEL.plist"
LOG_FILE="$HOME/Library/Logs/antigravity-proxy-gui-env.log"
DOMAIN="gui/$(id -u)"
DEFAULT_URL="socks5://127.0.0.1:7890"
DEFAULT_NO_PROXY="127.0.0.1,localhost,::1,*.local,.local"

usage() {
    cat <<EOF
Usage: $(basename "$0") <install|uninstall|status> [proxy-url]
       $(basename "$0") <on|off|status> [proxy-url]

  install, on [proxy-url]   Write and load the LaunchAgent, then export the
                            variables into the current GUI session.
  uninstall, off            Unload and delete the LaunchAgent, and unset the
                            variables from the current GUI session.
  status                    Show the LaunchAgent state and current values.

Environment:
  AGP_GUI_ENV_LABEL     LaunchAgent label (default: $LABEL)
  AGP_GUI_ENV_URL       Override the proxy URL for install
  AGP_GUI_ENV_NO_PROXY  Override NO_PROXY for install
EOF
}

resolve_settings() {
    local url="${AGP_GUI_ENV_URL:-}"
    local no_proxy="${AGP_GUI_ENV_NO_PROXY:-}"
    if [ -z "$url" ] && declare -F agp_export_proxy_env >/dev/null 2>&1; then
        if agp_export_proxy_env >/dev/null 2>&1; then
            url="${AGP_PROXY_URL:-}"
            [ -n "$no_proxy" ] || no_proxy="${NO_PROXY:-}"
        fi
    fi
    [ -n "$url" ] || url="${AGP_PROXY_URL:-$DEFAULT_URL}"
    [ -n "$no_proxy" ] || no_proxy="$DEFAULT_NO_PROXY"
    RESOLVED_PROXY_URL="$url"
    RESOLVED_NO_PROXY="$no_proxy"
}

xml_escape() {
    printf '%s' "$1" | sed -e 's/&/\&amp;/g' -e 's/</\&lt;/g' -e 's/>/\&gt;/g'
}

cmd_install() {
    resolve_settings
    local url="${1:-$RESOLVED_PROXY_URL}"
    local no_proxy="$RESOLVED_NO_PROXY"

    mkdir -p "$HOME/Library/LaunchAgents" "$(dirname "$LOG_FILE")"
    launchctl bootout "$DOMAIN/$LABEL" 2>/dev/null || true
    rm -f "$PLIST"

    local set_cmd
    set_cmd="launchctl setenv HTTPS_PROXY '$url'; launchctl setenv HTTP_PROXY '$url'; launchctl setenv ALL_PROXY '$url'; launchctl setenv https_proxy '$url'; launchctl setenv http_proxy '$url'; launchctl setenv all_proxy '$url'"
    if [ -n "$no_proxy" ]; then
        set_cmd="$set_cmd; launchctl setenv NO_PROXY '$no_proxy'; launchctl setenv no_proxy '$no_proxy'"
    fi

    cat > "$PLIST" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>Label</key>
    <string>$(xml_escape "$LABEL")</string>

    <key>ProgramArguments</key>
    <array>
        <string>/bin/sh</string>
        <string>-c</string>
        <string>$(xml_escape "$set_cmd")</string>
    </array>

    <key>RunAtLoad</key>
    <true/>

    <key>StandardOutPath</key>
    <string>$(xml_escape "$LOG_FILE")</string>
    <key>StandardErrorPath</key>
    <string>$(xml_escape "$LOG_FILE")</string>
</dict>
</plist>
EOF
    chmod 644 "$PLIST"
    plutil -lint "$PLIST" >/dev/null

    if ! launchctl bootstrap "$DOMAIN" "$PLIST"; then
        echo "Failed to load $PLIST" >&2
        return 1
    fi

    local i
    for i in 1 2 3 4 5; do
        [ -n "$(launchctl getenv HTTPS_PROXY 2>/dev/null || true)" ] && break
        sleep 0.2
    done

    echo "Installed: $PLIST"
    echo "Proxy:     $url"
    echo "HTTPS_PROXY=$(launchctl getenv HTTPS_PROXY 2>/dev/null || true)"
    echo "Note: quit and reopen Antigravity so it inherits the new environment."
}

cmd_uninstall() {
    launchctl bootout "$DOMAIN/$LABEL" 2>/dev/null || true
    rm -f "$PLIST"
    launchctl unsetenv HTTPS_PROXY HTTP_PROXY ALL_PROXY https_proxy http_proxy all_proxy NO_PROXY no_proxy 2>/dev/null || true
    echo "Uninstalled: $PLIST"
    echo "Proxy variables removed from the current GUI session."
}

cmd_status() {
    echo "label:   $LABEL"
    echo "plist:   $PLIST ($([ -f "$PLIST" ] && echo present || echo missing))"
    echo "domain:  $DOMAIN"
    for key in HTTPS_PROXY HTTP_PROXY ALL_PROXY NO_PROXY; do
        printf '%-10s %s\n' "$key" "$(launchctl getenv "$key" 2>/dev/null || true)"
    done
    launchctl print "$DOMAIN/$LABEL" 2>/dev/null | grep -E "state =|last exit code" || true
}

case "${1:-status}" in
    install|on) shift; cmd_install "${1:-}" ;;
    uninstall|off) cmd_uninstall ;;
    status) cmd_status ;;
    help|-h|--help) usage ;;
    *) usage; exit 2 ;;
esac
