# magpie-display

[English](README.en.md) | [硬件接线与配网](docs/hardware.md) | [通信协议规范](docs/protocol.md)

`magpie-display` 把 [Magpie](https://github.com/yetone/magpie) 记录的当日大模型调用、Token 消耗、
首字延迟和各家额度显示在桌面 1.3 寸 240x240 ST7789 彩屏上。
硬件兼容 ESP8266 NodeMCU v2 与开源的 SD2 小电视机身，固件基于 `TFT_eSPI` 2.5.0 与 `ArduinoJson` 6.20+ 直接绘制。

主机侧的 Go 服务 `magpie-adapter` 定时拉取 Magpie 接口，清洗敏感标签后在局域网提供带令牌认证的
`/snapshot` 与 `/details` 接口，也可直接走 USB 串口推送单行 JSON 帧。

| 实机轮播（SD2 小电视） | 五页界面轮播（同源渲染） |
| :---: | :---: |
| ![实机轮播](docs/images/demo-hardware.gif) | ![五页界面轮播](docs/images/demo-ui.gif) |

<details>
<summary>展开 15 帧全状态软件预览图（等待 / 在线 / 过期 / 离线 / 全部批次）</summary>

![界面预览](docs/images/preview-sheet.png)

</details>

## 显示内容与数据流

局域网模式下，屏幕按 8 秒间隔轮播 5 张页面；若未拉取到排行或额度明细（例如仅使用 USB 串口直连），则自动收缩为前 3 页：

1. `今日概览`：当日总调用次数、成功率与错误数、平均首字延迟（TTFT）、费用、会话数、重试数与解码速率。
2. `用量统计`：当日总 Token 数，以及输入、输出、缓存命中、推理四项明细。
3. `剩余额度`：按 3 次采集周期轮换展示可用额度窗口（百分比进度条或 `USD` / `CREDITS` 余额，归零时变红告警）。
4. `代理排行`：调用量前 6 的客户端排行（2 列 x 3 行）。
5. `提供商额度`：最多 12 个有效额度窗口，每屏 3 行，单次停留内每 4 秒翻一批。

```mermaid
flowchart LR
	M["Magpie API (/v1/magpie/usage, /v1/magpie/quotas)"] -->|"HTTPS 或回环 HTTP"| A["magpie-adapter (Go)"]
	A -->|"局域网 HTTP GET /snapshot (2s) + /details (4s)"| D["ESP8266 + 240x240 ST7789"]
	A -.->|"可选回退: USB 115200 NDJSON (v1)"| D
```

同一页面上的数值更新受 5 秒合并门限控制，只局部刷新变动数字区域；切页或在线状态变化时立即整屏重绘。
上游超过 60 秒未更新标记为「过期」，设备超过 45 秒未收到有效帧标记为「离线」。

## 下载代码

优先使用 SSH 克隆（公开仓库也需要登记公钥）：

```bash
git clone git@github.com:cdryzun/magpie-display.git
cd magpie-display
```

未配置 SSH 公钥时，可改用 HTTPS 匿名克隆：

```bash
git clone https://github.com/cdryzun/magpie-display.git
cd magpie-display
```

## 快速开始

### 1. 准备硬件与依赖

- 硬件：ESP8266 NodeMCU v2（兼容 SD2 小电视）+ 1.3 寸 240x240 ST7789 7 针 SPI 屏幕。
  引脚接线（`DC=D3, RST=D4, MOSI=D7, SCLK=D5, BL=D1`）与驱动见 [docs/hardware.md](docs/hardware.md)。
- 本地工具：Go 1.23+、PlatformIO Core、Python 3（含 `Pillow` 与 `pyserial`）、[Task](https://taskfile.dev)。

### 2. 编译并烧录固件

接好 USB 数据线后查看串口路径，编译并烧录固件：

```bash
task build
task upload PORT=/dev/ttyUSB0
```

macOS 下串口通常形如 `/dev/cu.usbserial-XXXX`。不传 `PORT` 时任务会尝试自动识别常见串口设备。

### 3. 安装并托管 `magpie-adapter`

从 GitHub Releases 下载预编译二进制（安装前自动校验 `SHA256SUMS.txt`），注册并检查本机后台服务：

```sh
curl -fsSL https://raw.githubusercontent.com/cdryzun/magpie-display/main/scripts/install.sh | sh \
	&& magpie-adapter server install \
	&& magpie-adapter server status
```

`scripts/install.sh` 支持 Linux（`amd64`、`arm64`、`mipsle`）与 macOS（`arm64`、`amd64`），
默认装入 `/usr/local/bin`，无写权限时装入 `~/.local/bin`。常用安装选项：

- 固定版本：`VERSION=v0.1.0 sh`（接在 `curl ... |` 之后）
- 镜像加速：`GITHUB_MIRROR=https://mirror.example.com sh`（或 `sh -s -- --mirror <url>`）
- 指定目录或卸载：`sh -s -- --dir ~/.local/bin` 或 `sh -s -- --uninstall`

`magpie-adapter server install` 会自动识别 `systemd`、OpenWrt `procd` 或 macOS `launchd`
（可用 `--manager` 指定、`--dry-run` 预览），默认监听 `:3470` 并每 `3s` 拉取 `http://127.0.0.1:3425`。
若设备令牌不存在，会自动生成 `0600` 权限的随机令牌文件（root 默认路径 `/etc/magpie/display-token`，
普通用户为 `~/.config/magpie-display/display-token`）。

写入 `0600` 权限的上游 API 密钥后重启服务（普通用户路径为 `~/.config/magpie-display/api-key`）：

```sh
umask 077
printf '%s\n' 'your-magpie-api-key' > /etc/magpie/api-key
magpie-adapter server restart
magpie-adapter server status
```

常用服务管理与版本子命令：

- `magpie-adapter server status`：检查二进制版本、服务状态、`0600` 密钥权限与本机 `/snapshot` 实时采样。
- `magpie-adapter server restart`：写入或轮换密钥后重启后台服务。
- `magpie-adapter server uninstall`：停止并移除服务单元（保留已生成的密钥与令牌文件）。
- `magpie-adapter version`：打印当前版本号与编译目标平台。

#### 备选方式：源码直接运行或容器部署

从源码前台启动适配器（非回环局域网 HTTP 需显式加 `--allow-insecure-http`，跨公网请用 `https://`）：

```sh
umask 077
printf '%s\n' 'your-magpie-api-key' > ./magpie-api.key
openssl rand -hex 32 > ./display.token
cd adapter
go run ./cmd/magpie-adapter \
	--url http://127.0.0.1:3425 \
	--api-key-file ../magpie-api.key \
	--listen :3470 \
	--display-token-file ../display.token \
	--interval 3s
```

`deploy/` 目录同时提供手动与容器化模板：

- 容器与编排：`deploy/Dockerfile`（基于 `distroless` 非 root 镜像）与 `deploy/docker-compose.yml`
- 服务单元模板：`deploy/systemd/magpie-adapter.service` 与 `deploy/openwrt/magpie-adapter.init`

### 4. 串口写入设备配网信息

读取已生成的 `display-token` 文件，向 ESP8266 写入 2.4 GHz Wi-Fi、适配器地址与设备令牌（保存在 EEPROM）：

```bash
python3 tools/provisioning/device_config.py /dev/ttyUSB0 WIFI <ssid> <password>
python3 tools/provisioning/device_config.py /dev/ttyUSB0 SRV <adapter-lan-ip>:3470
python3 tools/provisioning/device_config.py /dev/ttyUSB0 TOK "$(cat /etc/magpie/display-token)"
```

不使用 Wi-Fi 时，可跳过配网并直接走 USB 串口推送 v1 快照帧：

```sh
magpie-adapter \
	--url http://127.0.0.1:3425 \
	--api-key-file /etc/magpie/api-key \
	--port /dev/ttyUSB0 \
	--interval 3s
```

## 串口命令

串口速率固定为 `115200 8N1`，每条命令以换行符 `\n` 结尾。详细用法与排障输出见 [docs/hardware.md](docs/hardware.md)。

| 命令 | 作用 | 是否写入 EEPROM |
| :--- | :--- | :--- |
| `WIFI <ssid> <password>` | 保存 2.4 GHz Wi-Fi 凭据并重启设备 | 是 |
| `SRV <host:port>` | 保存 `magpie-adapter` 局域网地址并重启设备 | 是 |
| `TOK <token>` | 保存局域网拉取所用的 Bearer 令牌并重启设备 | 是 |
| `CFG` | 打印当前 `ssid`、`server` 及令牌是否已设置（不回显密码与明文令牌） | 否 |
| `SCAN` | 扫描周边可见的 2.4 GHz Wi-Fi 信道与信号强度 | 否 |
| `PAGE <1-5>\|AUTO` | 将屏幕固定在指定页码便于调试，或恢复自动轮播 | 否 |
| `RDTEST` | 绘制四色测试块并探测屏幕 `SDA` 引脚是否支持显存回读 | 否 |

## 目录结构

| 路径 | 说明 |
| :--- | :--- |
| `platformio.ini` | PlatformIO 构建配置（`nodemcuv2`，`TFT_eSPI` 2.5.0，`ArduinoJson` 6.20+） |
| `firmware/src/main.cpp` | Arduino 入口：EEPROM 配置加载、Wi-Fi 重连、HTTP 轮询、串口命令与 USB 回退 |
| `firmware/include/tft_setup.h` | ST7789 240x240 引脚、字库与 40 MHz SPI 配置，由 `TFT_eSPI` 自动发现 |
| `firmware/include/magpie/` | 无硬件耦合的核心头文件：`protocol.h`、`model.h`、`layout.h`、`glyphs.h`、`display.h`、`http_client.h`、`config.h`、`serial_cli.h` |
| `firmware/test/` | 主机侧原生 C++17 单元测试与 ASan/UBSan 执行脚本 `firmware/test/run_native.sh` |
| `adapter/cmd/magpie-adapter/` | Go 适配器入口（支持流模式、`server` 服务托管子命令与 `version`） |
| `adapter/internal/` | 适配器内部包：`config`、`protocol`、`upstream`、`server`、`serial`、`pipeline`、`service` |
| `scripts/install.sh` | 从 GitHub Releases 下载并校验 `SHA256SUMS.txt` 的 POSIX 安装脚本 |
| `deploy/` | Docker、Compose、systemd 与 OpenWrt 部署配置 |
| `tools/provisioning/device_config.py` | 交互式或命令行串口配网脚本，支持自动查找常见 USB 串口 |
| `tools/fontgen/generate.py` | 基于开源字体 Noto Sans SC Medium（SIL OFL-1.1）生成 4bpp 中文字模 `glyphs.h` |
| `tools/preview/` | 复用固件渲染代码的软件帧缓冲预览器，生成 `docs/images/preview-sheet.png` |
| `tools/scripts/check_repo.sh` | 仓库结构、许可证标识、敏感字符串与脚本语法检查 |

## 本地验证命令

日常改动后可直接运行 `Taskfile.yml` 中的任务验证：

```bash
task check                     # 运行 tools/scripts/check_repo.sh 检查仓库规范与脚本语法
task test                      # 运行 Go 竞态测试与 firmware/test/run_native.sh 原生套件
task build                     # 使用 PlatformIO 编译 ESP8266 固件
task preview                   # 编译主机侧预览器并渲染 .pio/preview/sheet.png
task verify                    # 依次执行仓库检查、全部测试、固件编译与界面预览渲染
task upload PORT=/dev/ttyUSB0  # 将固件烧录到指定串口设备
```

## 上游与参考项目

- Magpie（上游用量采集与配额服务）：<https://github.com/yetone/magpie>
- Magpie ESP32 显示端参考实现：<https://github.com/peterroe/magpie-usage-display>
- SD2 小电视硬件开源工程：<https://oshwhub.com/Q21182889/esp-xiao-dian-shi>

## 许可证

本项目采用 `MIT + NO CLAUDE License (MITNC-1.0)`（`SPDX-License-Identifier: LicenseRef-MITNC-1.0`）发布，
全文见 [LICENSE](LICENSE)。第三方库与开源字体许可声明见 [THIRD_PARTY_NOTICES](THIRD_PARTY_NOTICES)。
