# macOS 代理行为实测与最新做法（2026-12）

> 测试版本：Antigravity CLI `agy` 1.5.23；桌面端 `language_server` 2.36.0；macOS 27.3。
>
> 测试代理：[FlClash](https://github.com/chen08209/FlClash)，开启系统代理（HTTP/SOCKS `127.0.0.1:7890`），TUN 关闭。
>
> 测试方式：完全干净环境（`env -i`），没有 shell 代理变量，也没有运行本项目。

## 结论速览

| 目标 | 只开系统代理 | 说明 |
|------|--------------|------|
| `agy` CLI | ✅ 可用 | 1.5.23 会主动读取 macOS 系统代理 |
| 桌面端 Antigravity | ❌ 不可用 | Electron 走系统代理，但 `language_server` 直连 |
| 桌面端 + `HTTPS_PROXY` | ✅ 可用 | 注入环境变量即可，不需要 TUN |

---

## 1. CLI（`agy`）：只开系统代理即可

在没有任何代理环境变量的干净环境里直接执行：

```bash
env -i HOME="$HOME" PATH="/usr/bin:/bin" \
  "$HOME/.local/bin/agy" -p 'Reply with exactly: PURE-OK'
# PURE-OK
```

抓取运行中的连接可以看到 `agy` 的 ESTABLISHED 连接指向 `127.0.0.1:7890`。二进制里包含
`/usr/sbin/scutil`、`HTTPEnable`、`HTTPSProxy`、`SOCKSProxy`、`SOCKSPort` 等字符串，说明它会
读取 macOS 的系统代理配置，而不是只认环境变量。

**结论**：只开代理软件的系统代理就能使用 CLI，不需要 shell hook、不需要本项目、不需要 TUN。

> **例外**：`agy update` 的下载器不读取系统代理。实测直连更新服务器会超时，此时需要临时设置
> `HTTPS_PROXY`，或使用 TUN / 本项目启动器。

---

## 2. 桌面端：Electron 正常，`language_server` 不读系统代理

只开系统代理、直接启动 `Antigravity.app` 时：

| 进程 | 行为 |
|------|------|
| Electron / 网络服务 | ✅ 连接 `127.0.0.1:7890`（走系统代理） |
| `language_server` | ❌ 直连 `172.217.x.x:443`，长时间 `SYN_SENT` |

`language_server` 日志：

```text
State refresh took 10000ms
Error: context deadline exceeded
[auth-status] ... valid=false
```

表现是界面能启动，但聊天 / Agent 功能不可用。

注入 `HTTPS_PROXY` 后：

```text
language_server 环境：HTTPS_PROXY=socks5://127.0.0.1:7890
到 7890 的连接：11 条 ESTABLISHED
SYN_SENT：0
State refresh took 1801ms
[auth-status] ... valid=true
```

**结论**：桌面端必须让 `language_server` 拿到 `HTTPS_PROXY`（或使用 TUN 全局接管）。

---

## 3. 最新做法

### 3.1 CLI

只开代理软件的系统代理。无需额外配置。

### 3.2 桌面端（三选一）

1. **本项目启动器**（推荐）：按应用注入环境变量 / 代理参数，不影响其他 app。
2. **LaunchAgent + `launchctl setenv`**：不需要额外的 app 图标，点击原版 Antigravity 图标即可；
   代价是环境变量对**所有 GUI app** 生效。
3. **TUN**：兜底方案。

#### 方案 A：LaunchAgent（全局 GUI 环境）

适合已经在使用系统代理的场景。它把变量写入 launchd 的用户会话环境，LaunchServices
（Dock / Finder）启动的 app 会继承。

项目已内置安装命令：

```bash
./setup.sh gui-env on       # 安装并加载（默认读取当前代理配置）
./setup.sh gui-env status   # 查看状态
./setup.sh gui-env off      # 卸载并清除变量
```

默认 label 为 `com.antigravity-proxy.gui-env`，可用 `AGP_GUI_ENV_LABEL` 覆盖。
下面是它生成的 plist 模板。

plist 路径：`~/Library/LaunchAgents/com.antigravity-proxy.gui-env.plist`

```xml
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>Label</key>
    <string>com.antigravity-proxy.gui-env</string>

    <key>ProgramArguments</key>
    <array>
        <string>/bin/sh</string>
        <string>-c</string>
        <string>launchctl setenv HTTPS_PROXY socks5://127.0.0.1:7890; launchctl setenv HTTP_PROXY socks5://127.0.0.1:7890; launchctl setenv ALL_PROXY socks5://127.0.0.1:7890; launchctl setenv https_proxy socks5://127.0.0.1:7890; launchctl setenv http_proxy socks5://127.0.0.1:7890; launchctl setenv all_proxy socks5://127.0.0.1:7890; launchctl setenv NO_PROXY '127.0.0.1,localhost,::1,*.local,.local'; launchctl setenv no_proxy '127.0.0.1,localhost,::1,*.local,.local'</string>
    </array>

    <key>RunAtLoad</key>
    <true/>

    <key>StandardOutPath</key>
    <string>/Users/你的用户名/Library/Logs/antigravity-proxy-gui-env.log</string>
    <key>StandardErrorPath</key>
    <string>/Users/你的用户名/Library/Logs/antigravity-proxy-gui-env.log</string>
</dict>
</plist>
```

安装并加载：

```bash
launchctl bootout gui/$(id -u)/com.antigravity-proxy.gui-env 2>/dev/null || true
launchctl bootstrap gui/$(id -u) \
  ~/Library/LaunchAgents/com.antigravity-proxy.gui-env.plist
launchctl getenv HTTPS_PROXY
```

验证客户端：

```bash
lp=$(pgrep -f "Antigravity.app/Contents/Resources/bin/language_server" | head -1)
lsof -nP -a -p "$lp" -iTCP | grep 7890
grep -E "State refresh|valid=" ~/Library/Logs/Antigravity/language_server.log | tail
```

卸载：

```bash
launchctl bootout gui/$(id -u)/com.antigravity-proxy.gui-env 2>/dev/null || true
rm -f ~/Library/LaunchAgents/com.antigravity-proxy.gui-env.plist
launchctl unsetenv HTTPS_PROXY HTTP_PROXY ALL_PROXY https_proxy http_proxy all_proxy
```

---

## 4. 注意事项

- **全局影响**：LaunchAgent 设置的变量会被所有 GUI app 继承，不只是 Antigravity。
- **没有动态探测**：如果代理软件（FlClash）关闭，尊重这些变量的 app 会连不上，直到退出代理变量
  或重新开启代理。
- **已运行的 app 不会更新环境**：设置完成后需要退出并重新打开 Antigravity。
- **GUI app 不读 `~/.zshenv`**：从 Dock / Finder 启动的 app 不会加载 zsh 配置；`open --env` 只适用
  于从终端启动的场景。
- **不建议改 `Info.plist` 的 `LSEnvironment`**：虽然能实现 app 专属环境变量，但会破坏代码签名，
  且 app 更新会覆盖。
- 以上结论基于 `agy` 1.5.23 / `language_server` 2.36.0；升级后建议重新验证。
- Orca 的 `agy_acp_server.par` 不在本次测试范围内；如果使用 Orca native chat，仍建议按 README
  的 shell 环境变量方式配置。

---

## 5. 变更记录

- 2026-12-06：初版。基于 FlClash 系统代理、TUN 关闭的环境实测。
