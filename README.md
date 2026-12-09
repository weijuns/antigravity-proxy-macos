# Antigravity-Proxy for macOS

> 为 Antigravity 桌面端与 CLI 提供 **免 TUN、按应用生效** 的 SOCKS5 / HTTP 代理。
>
> 本项目是 [yuaotian/antigravity-proxy](https://github.com/yuaotian/antigravity-proxy) 的 macOS 原生移植，并吸收了
> [PR #148](https://github.com/yuaotian/antigravity-proxy/pull/148) 的启动守护、配置保护与一键向导思路。
>
> **2026-12 实测：Antigravity 2.39.0 起，官方客户端已能读取 macOS 系统代理。**
> 只开代理软件的系统代理即可，**不需要 TUN，也不需要本项目**；本项目主要面向旧版本、
> 按应用代理和地区诊断。
>
> **下载最新版：** [GitHub Releases](https://github.com/weijuns/antigravity-proxy-macos/releases/latest)

---

## 目录

- [它解决什么问题](#它解决什么问题)
- [macOS 上的实现方式](#macos-上的实现方式)
- [环境要求](#环境要求)
- [实测记录与最新做法](docs/macos-proxy-behavior.md)
- [快速开始](#快速开始)
- [命令行用法](#命令行用法)
- [配置说明](#配置说明)
- [日志与排障](#日志与排障)
- [更新机制](#更新机制)
- [与 Windows 版的差异](#与-windows-版的差异)
- [从源码构建](#从源码构建)
- [测试](#测试)
- [已知限制](#已知限制)
- [许可与致谢](#许可与致谢)

---

## 它解决什么问题

- **Antigravity 2.39.0 之前**，在部分网络环境下不遵守系统代理，必须开 Clash TUN 才能联网。
- **2.39.0 起官方客户端已能读取 macOS 系统代理**，只开代理软件的系统代理即可，不再需要 TUN。
- TUN 会接管全部流量、影响本地开发，而且通常需要更高权限。
- 本工具只让 **Antigravity 相关进程** 走代理，其他应用完全不受影响；主要适用于旧版本、
  按应用代理和地区诊断。

核心特性：

| 特性 | 说明 |
|------|------|
| 免 TUN | 不需要虚拟网卡，不需要全局接管 |
| 按进程生效 | 仅注入/配置 Antigravity 及其子进程 |
| SOCKS5 / HTTP CONNECT | 复用 Windows 版的配置格式 |
| FakeIP | 拦截 `getaddrinfo`，把域名保留到 SOCKS5 握手阶段 |
| 路由规则 | 支持域名通配符、CIDR、端口、协议、直连/代理 |
| 子进程继承 | Electron Helper、`language_server`、`agy` 自动走代理 |
| 防止更新覆盖 | 配置与注入库放在 `~/Library/Application Support`，Squirrel 更新不会删除 |
| 原生启动器 | 中/英/俄三语，自动修复、端口探测、运行中重启提示 |
| 资格诊断 | `agp-diagnose` 区分出口 IP 与账号关联地区原因（对齐上游 v2.6.6） |
| CLI 支持 | `agy-proxy` 包装器让 Antigravity CLI 走代理 |

---

## macOS 上的实现方式

macOS 没有 Windows 的 DLL 搜索顺序劫持，Antigravity 的进程结构也不同。本移植采用三层机制：

### 1. Electron 进程：DYLD 注入 + 函数拦截

启动器用 `DYLD_INSERT_LIBRARIES` 注入 `libantigravity_proxy.dylib`。该库通过
`__DATA,__interpose` 拦截：

- `connect`（TCP）
- `getaddrinfo` / `gethostbyname` / `gethostbyname2`（FakeIP）
- `close` / `dup` / `dup2`（fd 状态清理）
- `send` / `recv` / `sendto` / `recvfrom`（流量统计与 UDP 策略）
- `posix_spawn` / `posix_spawnp` / `execve`（子进程环境继承）

已实测：主进程、Renderer、GPU、NetworkService 都能成功注入并拦截。

### 2. Chromium 网络栈：命令行代理开关

启动器给 Antigravity 追加：

```
--proxy-server=socks5://127.0.0.1:7890
--proxy-bypass-list=localhost;127.0.0.1;::1;<local>;...直连规则...
--disable-quic
```

这样 Chromium 的 DNS 由代理远端解析，避免本地 DNS 污染 / DoH 失败；`--disable-quic`
让 SOCKS5 不支持 UDP 时自动走 TCP。

### 3. Go 二进制：标准代理环境变量

`language_server` 和 `agy` 是开启了 hardened runtime 的 Go 程序，**无法注入 dylib**。
实测它们完整支持 `HTTPS_PROXY` / `HTTP_PROXY`（包括 `socks5://`），因此启动器会导出：

```
HTTPS_PROXY / HTTP_PROXY / ALL_PROXY / NO_PROXY
```

并为子进程补齐同样的环境变量。已抓到 `language_server` 通过代理发起
`CONNECT daily-cloudcode-pa.googleapis.com:443`。

> 这三层是互补的：Chromium 开关覆盖渲染层，环境变量覆盖 Go 层，dylib 覆盖其余
> libc/Node 调用并实现 FakeIP、路由与日志。

---

## 环境要求

- macOS 13 或更新（已在 macOS 15.8 arm64 验证）
- 已安装 Antigravity：默认 `/Applications/Antigravity.app`
- 本地代理软件：Clash / Mihomo / v2rayN / Surge 等，提供 SOCKS5 或 HTTP 端口
- 从源码构建需要 Xcode Command Line Tools：

```bash
xcode-select --install
```

> Apple Silicon 上注入库必须签名。构建脚本会自动 ad-hoc 签名；启动器每次启动也会
> 重新签名安装到 Application Support 的副本。

---

## 快速开始

### 最短路径

> **Antigravity 2.39.0+ / `agy` 1.5.23+**：只开代理软件的系统代理即可，客户端和 CLI
> 都能直接使用；不需要 TUN，也不需要安装本项目。中文界面见下方
> [中文汉化](#中文汉化推荐搭配)。

如果你使用的是旧版本，或需要按应用代理 / 诊断，再安装本项目。

从 [Releases](https://github.com/weijuns/antigravity-proxy-macos/releases/latest) 下载
`antigravity-proxy-macos-arm64.tar.gz`，解压后执行：

```bash
./setup.sh install --yes   # 安装/修复应用与命令行工具
./setup.sh gui-env on      # 仅旧版本或需要显式环境变量时
```

- **CLI**：`agy` 1.5.23+ 会读取 macOS 系统代理，只开系统代理即可。
- **桌面端**：2.39.0+ 直接读系统代理；`gui-env on` 仅用于旧版本或需要显式 `HTTPS_PROXY` 的场景，
  撤销用 `./setup.sh gui-env off`。
- **旧版本 / Orca native chat**：仍需要环境变量时，额外执行 `./setup.sh shell-hook on`。
- **想用自带启动器**：也可以双击安装后的 **Antigravity Proxy**。
- **中文界面**：推荐搭配 [antigravity-langpack](https://github.com/CHANPAJN/antigravity-langpack)，
  免改 `app.asar`、不影响自动更新，详见下方。

> `gui-env` 是全局 GUI 环境变量；代理软件关闭时，依赖这些变量的 app 会连不上。
> 完整实测与说明见 [docs/macos-proxy-behavior.md](docs/macos-proxy-behavior.md)。

### 方式 B：手动安装

```bash
make app
ditto build/AntigravityProxy.app "$HOME/Applications/AntigravityProxy.app"
mkdir -p "$HOME/Library/Application Support/AntigravityProxy"
cp config.json "$HOME/Library/Application Support/AntigravityProxy/config.json"
open "$HOME/Applications/AntigravityProxy.app"
```

### 首次启动会发生什么

1. 读取稳定配置（不会因 Antigravity 更新而丢失）。
2. 自愈：如果注入库缺失或版本不一致，从 app 包内重新复制并签名。
3. 检查代理端口是否可连接；不可连时会询问是否仍要启动。
4. 如果 Antigravity 已在运行，会询问“退出并重启 / 仅激活 / 取消”。
5. 注入 `DYLD_INSERT_LIBRARIES`、代理环境变量和 Chromium 开关后启动。
6. 根据 `ui.load_notify` 显示一次启动结果（可设为 `none` 关闭）。

---

## 命令行用法

安装后 `~/.local/bin/` 下会有：

| 命令 | 作用 |
|------|------|
| `agy-proxy [args...]` | 以代理环境运行 Antigravity CLI（`agy`） |
| `agy-proxy --agp-status` | 显示 CLI 当前使用的代理 |
| `agp-run <command> [args...]` | 以代理环境运行任意命令 |
| `agp-status` | 查看桌面端 + CLI 的完整状态 |
| `agp-diagnose` | 诊断“地区不支持 / 账号被拒”，区分 IP 原因与账号原因 |

示例：

```bash
# 让 CLI 走代理
agy-proxy --print "hello"

# 用代理运行 curl
agp-run curl -s https://www.googleapis.com/

# 查看状态
agp-status

# 遇到 User location is not supported 时先跑诊断
agp-diagnose
```

如果 `~/.local/bin` 不在 `PATH` 中：

```bash
echo 'export PATH="$HOME/.local/bin:$PATH"' >> ~/.zshrc
```

### 让 `agy` 自动走代理

> **2026-12 实测更新**：`agy` 1.5.23 起会主动读取 macOS 系统代理（内部使用
> `scutil`）。只要代理软件开启了系统代理，通常无需额外配置即可使用 CLI。
> `HTTPS_PROXY` / `agy-proxy` 仍然适用于 `agy update`、部分非交互场景，以及
> 桌面端的 `language_server`。完整实测与最新做法见
> [docs/macos-proxy-behavior.md](docs/macos-proxy-behavior.md)。

如果你使用的是较旧版本，或需要显式控制，仍可启用 shell 钩子（可选）：

```bash
./setup.sh shell-hook on
source ~/.zshrc   # 或打开新终端
```

之后直接输入 `agy` 也会自动经过 `agy-proxy`。关闭：

```bash
./setup.sh shell-hook off
```

> `agy-proxy` 只设置环境变量，不修改 `agy` 本体；因此 Antigravity CLI 升级后依然有效。
> 非交互脚本中请显式使用 `agy-proxy ...`。

### 桌面端 Antigravity（2.39.0+ 不再需要；旧版本可选）

**2.39.0 起 `language_server` 也会读取 macOS 系统代理**，只开系统代理即可，不再需要这一步。
如果你使用旧版本，或需要显式环境变量，项目内置了 LaunchAgent 方案，
不需要额外的 app 图标，点原版 Antigravity 图标即可生效：

```bash
./setup.sh gui-env on      # 安装并加载 LaunchAgent
./setup.sh gui-env status  # 查看状态
./setup.sh gui-env off     # 卸载并清除变量
```

注意：这是全局 GUI 环境变量，所有 GUI app 都会继承；代理软件关闭时，依赖这些变量的
app 会连不上。详见 [docs/macos-proxy-behavior.md](docs/macos-proxy-behavior.md)。

### 中文汉化（推荐搭配）

Antigravity 官方客户端没有内置中文。推荐搭配
[antigravity-langpack](https://github.com/CHANPAJN/antigravity-langpack)
（LINUX DO [介绍帖](https://linux.do/t/topic/3236585)），搭配本项目使用体验更佳：

- 免改 `app.asar`、不破坏 macOS 签名，客户端自动更新后仍然生效
- 15 种语言 × 3,003 条离线词库，设置面板内实时切换
- 与本项目的免 TUN 代理方案完全兼容

```bash
curl -fsSL https://raw.githubusercontent.com/CHANPAJN/antigravity-langpack/main/install.sh \
  | sh -s -- --lang zh-CN
```

> 这是第三方开源项目（MIT），安装、卸载与更多语言见其 README。

### 在 Orca 里使用 Antigravity 对话

Orca 的 native Antigravity chat 使用自带的 `agy_acp_server.par`。这个 Go 进程**不读 macOS
系统代理**，只认 `HTTPS_PROXY` 等环境变量；而 Orca 默认
`nativeChatInheritShellEnvironment = true`，会从登录 shell 捕获环境变量。

执行一次：

```bash
./setup.sh shell-hook on
source ~/.zshenv     # 或打开新终端
```

它会把代理环境变量写进 `~/.zshenv`（所有 zsh 会话可见），并把 `agy()` 函数写进
`~/.zshrc`。之后：

1. 关闭 Orca 里旧的 Antigravity 对话；
2. 重新开一个 Antigravity 对话；
3. 新的 `agy_acp_server.par` 进程会带上 `HTTPS_PROXY`，通过本地代理访问 Google。

> 不需要完整重启 Orca。但旧对话对应的 ACP 进程已经用旧环境启动，必须关闭并重新打开
> 对话（或重启 Orca）才会换用新环境。
>
> `~/.zshenv` 的代理变量对所有 zsh 命令生效，`NO_PROXY` 已包含
> `127.0.0.1`、`localhost`、`*.local` 和私有网段。关闭可用
> `./setup.sh shell-hook off`。
>
> Orca 的 `Settings → Advanced → Network → HTTP Proxy` 主要用于 Orca 自身和终端类
> agent；native Antigravity chat 走的是上面的登录 shell 环境。

### setup.sh 命令

```bash
./setup.sh install [--autostart] [--yes]
./setup.sh update [package.tar.gz]     # 在线更新，保留自定义端口
./setup.sh port                        # 交互式修改代理地址/端口/类型
./setup.sh doctor                      # 诊断
./setup.sh status                      # 状态
./setup.sh autostart on|off            # 登录时自动启动
./setup.sh gui-env on|off|status       # 桌面端 GUI 代理环境（LaunchAgent）
./setup.sh uninstall [--purge]         # 卸载（--purge 同时删配置/日志）
```

不带参数运行 `./setup.sh` 会进入中/英/俄三语交互菜单（按 `L` 切换语言）。

---

## 配置说明

稳定路径：

```
~/Library/Application Support/AntigravityProxy/config.json
```

日志路径：

```
~/Library/Logs/AntigravityProxy/
```

### 基础配置

```json
{
  "log_level": "info",
  "proxy": { "host": "127.0.0.1", "port": 7890, "type": "socks5" },
  "fake_ip": { "enabled": true, "cidr": "198.18.0.0/15" },
  "timeout": { "connect": 5000, "send": 5000, "recv": 5000 },
  "ui": { "load_notify": "once" },
  "child_injection": true,
  "target_processes": ["Antigravity", "language_server", "node", "agy", "antigravity-acp"],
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
```

| 字段 | 默认 | 说明 |
|------|------|------|
| `proxy.type` | `socks5` | `socks5` 或 `http`（`https` 视为 `http`） |
| `proxy.host/port` | `127.0.0.1:7890` | 本地代理地址 |
| `fake_ip.enabled` | `true` | 域名解析为 `198.18.0.0/15` 假 IP，连接时还原域名 |
| `ui.load_notify` | `once` | `once` / `messagebox` / `none` |
| `child_injection` | `true` | 子进程是否继续注入 |
| `target_processes` | 见上 | 进程名过滤（子串匹配） |
| `proxy_rules.allowed_ports` | `[80,443]` | 仅这些端口走代理；空数组=全部 |
| `proxy_rules.dns_mode` | `direct` | 53 端口直连或走代理 |
| `proxy_rules.ipv6_mode` | `proxy` | `proxy` / `direct` / `block` |
| `proxy_rules.udp_mode` | `block` | `block` / `direct` / `proxy`（见“已知限制”） |

### 路由规则

```json
{
  "proxy_rules": {
    "routing": {
      "enabled": true,
      "priority_mode": "order",
      "default_action": "proxy",
      "use_default_private": true,
      "rules": [
        {
          "name": "corp-direct",
          "enabled": true,
          "action": "direct",
          "domains": ["*.corp.example.com", ".internal"],
          "ip_cidrs_v4": ["10.0.0.0/8", "192.168.0.0/16"],
          "ip_cidrs_v6": ["fc00::/7"],
          "ports": ["22", "8000-8100"],
          "protocols": ["tcp"]
        }
      ]
    }
  }
}
```

说明：

- `action` 只能是 `direct` / `proxy`。
- 域名支持 `*`、`?`、`.example.com`（同时匹配根域和子域）。
- 端口支持单值和范围；端口只是过滤条件，规则还需要域名或 CIDR 才能命中。
- `use_default_private=true` 会自动把 RFC1918、loopback、link-local 设为直连。
- 直连规则会同步写进 Chromium 的 `--proxy-bypass-list` 和 `NO_PROXY`。

### 配置网页工具

`config-web.html` 是上游的可视化配置编辑器，可导入/导出 `config.json`：

```bash
open resources/config-web/index.html
```

---

## 日志与排障

### 1. 先看注入日志

```
~/Library/Logs/AntigravityProxy/proxy-YYYYMMDD.log
```

正常情况下应看到：

```
Antigravity-Proxy dylib loaded (macOS build) ... process=Antigravity
Network hooks active: process=Antigravity, proxy=socks5://127.0.0.1:7890
Proxied daily-cloudcode-pa.googleapis.com:443 via socks5://...
```

如果日志目录不可写（沙箱进程），会自动回退到：

```
/tmp/antigravity-proxy-<uid>/proxy-YYYYMMDD.log
```

### 2. 检查状态

```bash
./setup.sh doctor
# 或
agp-status
```

输出包括 Antigravity 路径、配置路径、注入库、代理可达性、签名状态。

### 3. 代理端口不通

```bash
nc -z -w 1 127.0.0.1 7890 && echo OK
```

确认 Clash/Mihomo 的 **混合端口** 或 **SOCKS5 端口** 已开启。
Clash 默认：混合 `7890`，SOCKS5 `7891`。

### 4. 启动器提示“未确认代理 Hook”

- 检查 `libantigravity_proxy.dylib` 是否存在且已签名：

```bash
codesign -v "$HOME/Library/Application Support/AntigravityProxy/libantigravity_proxy.dylib"
```

- 确认不是从 App Store 安装的被 SIP 限制的副本。
- 确认 `config.json` 能解析：

```bash
"$HOME/Applications/AntigravityProxy.app/Contents/MacOS/AntigravityProxyLauncher" --check
```

### 5. 应用更新后代理失效

Antigravity 由 Squirrel 自动更新。更新后若应用自行重启，可能绕过启动器，
此时 **退出 Antigravity，再双击 Antigravity Proxy** 即可。配置与注入库不会丢。

### 6. Orca 里的 Antigravity 对话无法使用

先确认新对话的 ACP 进程是否带上了代理环境：

```bash
ps eww -p "$(pgrep -f agy_acp_server.par | tail -1)" | tr ' ' '\n' | grep -i proxy
lsof -nP -p "$(pgrep -f agy_acp_server.par | tail -1)" | grep 7890
```

如果看不到 `HTTPS_PROXY`，或看到进程直连 `172.217.x.x:443`（SYN_SENT），执行：

```bash
./setup.sh shell-hook on
source ~/.zshenv
```

然后**关闭旧对话并新开一个**。Orca 的 native chat 环境是启动 ACP 时快照的，旧进程
不会自动更新。实测修复后，ACP 进程会显示到 `127.0.0.1:7890` 的 ESTABLISHED 连接，
对话也能正常返回内容。

### 7. CLI 登录不上 / 模型列表超时

先确认代理链路：

```bash
agy-proxy models          # 能列出模型说明已登录且网络正常
agy-proxy --agp-status    # 查看当前代理
```

如果 `agy-proxy models` 正常，但直接运行 `agy` 失败，说明没有走代理。
执行：

```bash
./setup.sh shell-hook on && source ~/.zshrc
```

登录流程本身在浏览器中完成。macOS 系统代理已指向本地代理时（`scutil --proxy`
显示 `HTTPProxy : 127.0.0.1 7890`），浏览器会自动走代理；否则请先在浏览器
或系统设置里开启代理，再打开 CLI 给出的 `accounts.google.com` 登录链接。

> 不要手动删除 `~/.gemini/jetski-standalone-oauth-token` 或钥匙串里的
> Antigravity 凭据。桌面端和 CLI 共用登录状态；如果确实需要重新登录，请使用
> CLI/TUI 里提供的退出登录入口。

### 7.1 `User location is not supported` / 资格被拒

Antigravity 聊天秒退并提示：

```
FAILED_PRECONDITION (code 400): User location is not supported for the API use.
```

这表示 Google 判定当前会话的**地区**不受支持。可能是出口 IP，也可能是
Google 账号《服务条款》关联地区，客户端日志不会直接说明。先运行：

```bash
agp-diagnose
```

它会用 Google 自己给出的信号做排除：

- **匿名 Gemini API 探测**：返回 `API_KEY_INVALID` 说明出口地区已放行；
  返回地区错误说明出口 IP 被拒。
- **agy 登录日志**：最近 12 个会话里的 `failure_kind=ineligible` /
  `User location is not supported`，以及 Google 报告的 `Detected location`。
- 刻意忽略 AICode FetchConfig 的 `LOCATION_NOT_ELIGIBLE` / `error_number 1008`：
  该接口在正常会话里每分钟都会失败，不能当作被拒证据（与上游 v2.6.6 一致）。

结论与处理：

| 结论 | 含义 | 处理 |
|------|------|------|
| `ip` | 出口 IP 被判定为不支持地区 | 换节点，优先住宅/ISP 出口，避免机房 IP；确保所有 Antigravity 域名走同一节点 |
| `account` | 出口已通过地区检查，账号可疑 | 用 <https://policies.google.com/country-association-form> 申请修改关联地区，或换用支持地区的账号 |
| `unknown` | 探测失败，证据不足 | 检查代理后重试；仍被拒先换节点 |

> 实测：同一个 VPS 换协议没用（出口 IP 相同）；公共 GeoIP 显示 US/JP 也不代表
> Antigravity 会放行，机房 IP 经常被 Google 单独判定。`setup.sh doctor` 也会
> 自动附带这份诊断。

如果诊断里出现：

```
⚠ 公网 IPv6 直连出口: CN (与代理出口不同)
```

说明本机有公网 IPv6，但代理软件没有接管 IPv6（例如 FlClash 的 `ipv6: false`），
部分应用可能绕过代理直接从 IPv6 出去。处理方式二选一：

- 在 FlClash 里开启 IPv6 接管（节点需支持 IPv6），或
- 在系统设置里关闭该网卡的 IPv6

> 排查思路：如果客户端所有连接都到了 `127.0.0.1:7890`，但 Google 仍报
> `Detected location: CN`，先对比同一账号换节点后是否恢复。若换节点就恢复，
> 说明是出口 IP 在 Google 内部库里的判定，不是本地代理泄漏；`agp-diagnose`
> 的 IPv6 检查用于排除另一条真实的绕过路径。

### 8. 首次打开被 Gatekeeper 拦截

本工具使用 ad-hoc 签名（没有 Apple 开发者证书）。如果系统提示“无法验证开发者”：

```bash
xattr -dr com.apple.quarantine "$HOME/Applications/AntigravityProxy.app"
```

`setup.sh install/update` 会自动尝试移除 quarantine 标记。

### 9. 关闭启动提示

```json
"ui": { "load_notify": "none" }
```

---

## 更新机制

### 本工具自身

```bash
./setup.sh update
```

- 通过配置的代理访问 GitHub Release；
- 支持 `updates.mirrors`（与 Windows 版一致）；
- **保留用户配置**：`proxy.host/port/type`、路由规则、UI 设置等全部继承；
- 旧配置自动备份为 `config.json.bak`。

> 默认查找的资产名是 `antigravity-proxy-macos-arm64.tar.gz`。可用
> `AGP_UPDATE_REPO` / `AGP_UPDATE_ASSET` / `AGP_UPDATE_URL` 覆盖。

### Antigravity 自身更新

- 稳定配置与注入库位于 `~/Library/Application Support/AntigravityProxy/`，
  不在 app 包内，Squirrel 覆盖 app 时不会删除。
- 每次通过启动器打开都会 **自愈**：发现注入库缺失或变化就重新安装。
- app 包内的资源更新时，启动器会按内容比较并同步到稳定目录。

---

## 与 Windows 版的差异

| 项目 | Windows | macOS |
|------|---------|-------|
| 注入方式 | `version.dll` 搜索顺序劫持 + MinHook | `DYLD_INSERT_LIBRARIES` + `__DATA,__interpose` |
| 配置位置 | 程序目录 | `~/Library/Application Support/AntigravityProxy/` |
| Chromium 代理 | 仅 Hook | Hook + `--proxy-server` |
| Go 进程 | MinHook 注入 | 无法注入，使用 `HTTPS_PROXY` |
| 防更新 | 启动器复制 DLL | 稳定目录天然免疫 + 启动器自愈 |
| CLI | `dbghelp.dll` shim | `agy-proxy` 环境变量包装器 |
| 权限 | 普通用户 | 普通用户（无需 root，无需 TUN） |

未移植/不适用：`version.dll` 导出转发、`dbghelp.dll`、Windows 注册表提示、
WinHTTP 更新检查等。

---

## 从源码构建

```bash
make            # 构建 dylib + 启动器 + app 包
make app        # 同上
make test       # 单元测试
make dist       # 生成 dist/antigravity-proxy-macos-arm64.tar.gz
make install    # 构建并调用 setup.sh install --yes
```

产物：

```
build/libantigravity_proxy.dylib
build/AntigravityProxyLauncher
build/AntigravityProxy.app
```

依赖：

- Xcode Command Line Tools（clang / codesign / ditto）
- 无第三方运行时依赖
- `include/nlohmann/json.hpp`（MIT，已随仓库提供）

---

## 测试

```bash
make test
bash tests/run_integration.sh
```

集成测试会：

1. 启动一个本地 mock SOCKS5 服务；
2. 用 `DYLD_INSERT_LIBRARIES` 注入测试客户端；
3. 验证 `getaddrinfo` 返回 FakeIP；
4. 验证 SOCKS5 服务收到的是 **域名** 而不是 IP；
5. 验证客户端收到正常响应。

---

## 已知限制

1. **UDP 代理模式尚未实现**：`udp_mode` 支持 `block` 和 `direct`；`proxy`/`auto`
   会自动阻断并写一条警告，避免 UDP 直连泄漏。Chromium 已通过 `--disable-quic`
   回退 TCP，`language_server`/`agy` 本身走 TCP，因此默认配置不受影响。
   `udp_mode=block` 时仍会放行 loopback、UDP/53，以及命中 `direct` 路由规则
   （含内置私有网段）的流量，保证局域网 P2P 可用（对齐上游 v2.6.5）。
2. **不支持代理认证**：与上游一致，仅支持无认证的 SOCKS5 / HTTP CONNECT。
3. **协议链接（`antigravity://`）** 由系统直接唤起 Antigravity，不会经过启动器；
   如需代理，请先退出再从启动器打开。
4. macOS 的 hardened runtime 限制了向 `language_server` 注入；本移植用环境变量
   解决，没有修改 Google 的签名二进制。
5. 不支持 Intel Mac 的通用二进制（当前构建为本机架构；可在 Intel 上重新 `make`）。

---

## 许可与致谢

- 本移植遵循上游项目的 **BSD-2-Clause** 许可。
- 上游：<https://github.com/yuaotian/antigravity-proxy>
- 启动守护/配置继承思路参考 PR #148（Sacilave）。
- `nlohmann/json` 采用 MIT 许可。

本项目仅用于个人合法网络环境下的代理配置，请遵守当地法律法规与目标服务条款。
