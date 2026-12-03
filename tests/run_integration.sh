#!/bin/bash
# End-to-end test: inject the dylib into a small client, verify FakeIP + SOCKS5.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TMP="$(mktemp -d /tmp/agp-integration.XXXXXX)"
PORT=17890
SERVER_PID=""

cleanup() {
    if [ -n "$SERVER_PID" ]; then
        kill "$SERVER_PID" 2>/dev/null || true
        wait "$SERVER_PID" 2>/dev/null || true
    fi
    if [ "${AGP_KEEP_TMP:-0}" != "1" ]; then
        rm -rf "$TMP"
    else
        echo "kept: $TMP"
    fi
}
trap cleanup EXIT

cd "$ROOT"
make dylib >/dev/null
mkdir -p "$TMP/build" "$TMP/logs" "$TMP/run" "$TMP/appsupport"
clang -O1 -o "$TMP/build/test_client" tests/test_client.c

cat > "$TMP/config.json" <<EOF
{
  "_version": "integration-test",
  "log_level": "debug",
  "proxy": {"host": "127.0.0.1", "port": $PORT, "type": "socks5"},
  "fake_ip": {"enabled": true, "cidr": "198.18.0.0/15"},
  "timeout": {"connect": 3000, "send": 3000, "recv": 3000},
  "child_injection": true,
  "child_injection_mode": "inherit",
  "target_processes": [],
  "proxy_rules": {
    "allowed_ports": [80, 443],
    "dns_mode": "direct",
    "ipv6_mode": "proxy",
    "udp_mode": "block",
    "udp_fallback": "block",
    "routing": {
      "enabled": true,
      "priority_mode": "order",
      "default_action": "proxy",
      "use_default_private": true,
      "rules": []
    }
  }
}
EOF

python3 tests/mock_socks5.py "$PORT" "$TMP/socks.log" >"$TMP/socks.out" 2>&1 &
SERVER_PID=$!
for _ in $(seq 1 50); do
    if grep -q "listening" "$TMP/socks.out" 2>/dev/null; then break; fi
    sleep 0.1
done

set +e
DYLD_INSERT_LIBRARIES="$ROOT/build/libantigravity_proxy.dylib" \
AGP_CONFIG_PATH="$TMP/config.json" \
AGP_APP_SUPPORT_DIR="$TMP/appsupport" \
AGP_LOG_DIR="$TMP/logs" \
AGP_RUNTIME_DIR="$TMP/run" \
"$TMP/build/test_client" httpbin.org 80 >"$TMP/client.out" 2>"$TMP/client.err" &
CLIENT_PID=$!
( sleep 20; kill -9 "$CLIENT_PID" 2>/dev/null ) &
WATCHDOG_PID=$!
wait "$CLIENT_PID"
CLIENT_RC=$?
kill "$WATCHDOG_PID" 2>/dev/null || true
wait "$WATCHDOG_PID" 2>/dev/null || true
set -e

echo "--- client stdout"
cat "$TMP/client.out"
echo "--- client stderr"
cat "$TMP/client.err"
echo "--- socks requests"
cat "$TMP/socks.log" 2>/dev/null || true
echo "--- hook log"
cat "$TMP/logs"/*.log 2>/dev/null || true

if [ "$CLIENT_RC" -ne 0 ]; then
    echo "FAIL: client exited with $CLIENT_RC"
    exit 1
fi
if ! grep -q "httpbin.org:80" "$TMP/socks.log" 2>/dev/null; then
    echo "FAIL: SOCKS5 server did not receive the hostname (FakeIP/SOCKS5 domain path failed)"
    exit 1
fi
if ! grep -q "Network hooks active" "$TMP/logs"/*.log 2>/dev/null; then
    echo "FAIL: hook initialization not observed in the log"
    exit 1
fi

echo "integration: OK"
