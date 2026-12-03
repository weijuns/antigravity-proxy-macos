#!/bin/bash
# Shared environment setup for the Antigravity-Proxy command-line wrappers.
# This file is meant to be sourced, not executed.
#
# It reads the same stable config.json used by the desktop launcher and
# exports standard proxy environment variables. Go-based tools (agy,
# language_server) honour these directly, including socks5:// URLs.

agp_find_launcher() {
    local candidates=()
    [ -n "${AGP_LAUNCHER:-}" ] && candidates+=("$AGP_LAUNCHER")
    candidates+=(
        "$HOME/Applications/AntigravityProxy.app/Contents/MacOS/AntigravityProxyLauncher"
        "/Applications/AntigravityProxy.app/Contents/MacOS/AntigravityProxyLauncher"
    )
    if [ -n "${AGP_REPO_ROOT:-}" ]; then
        candidates+=("$AGP_REPO_ROOT/build/AntigravityProxy.app/Contents/MacOS/AntigravityProxyLauncher")
    fi
    local candidate
    for candidate in "${candidates[@]}"; do
        if [ -n "$candidate" ] && [ -x "$candidate" ]; then
            printf '%s\n' "$candidate"
            return 0
        fi
    done
    return 1
}

agp_export_proxy_env() {
    export AGP_CONFIG_PATH="${AGP_CONFIG_PATH:-$HOME/Library/Application Support/AntigravityProxy/config.json}"

    local launcher
    if ! launcher="$(agp_find_launcher)"; then
        echo "Antigravity-Proxy launcher not found. Run setup.sh install first." >&2
        return 1
    fi

    local proxy_url
    if ! proxy_url="$(AGP_CONFIG_PATH="$AGP_CONFIG_PATH" "$launcher" --proxy-url 2>/dev/null)"; then
        echo "Unable to read proxy configuration: $AGP_CONFIG_PATH" >&2
        return 1
    fi

    local no_proxy
    no_proxy="$(AGP_CONFIG_PATH="$AGP_CONFIG_PATH" "$launcher" --no-proxy 2>/dev/null || true)"

    export AGP_PROXY_URL="$proxy_url"
    export HTTPS_PROXY="$proxy_url"
    export HTTP_PROXY="$proxy_url"
    export ALL_PROXY="$proxy_url"
    export https_proxy="$proxy_url"
    export http_proxy="$proxy_url"
    export all_proxy="$proxy_url"
    if [ -n "$no_proxy" ]; then
        export NO_PROXY="$no_proxy"
        export no_proxy="$no_proxy"
    fi
    return 0
}
