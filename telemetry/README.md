# Speeduck 遥测后端

```
树莓派（车上）                                   Cloudflare（免费计划）                     任何浏览器
┌──────────────────────────┐   4G / WebSocket   ┌──────────────────────────────┐   WebSocket   ┌──────────┐
│ speeduck_canlog  录全部报文 │ ─────────────────▶ │ Worker：托管网页              │ ───────────▶ │ 遥测网页 │
│ speeduck_uplink  解码并上推 │ ◀── 回报率指令 ─── │ Durable Object：转发给所有网页 │ ◀── 指令 ─── │          │
│                  上传日志   │ ── HTTPS PUT ────▶ │   保存最近历史、日志文件       │ ── 下载 ───▶ │          │
└──────────────────────────┘                    └──────────────────────────────┘               └──────────┘
```

- 车上只往外推**一份**数据，看的人再多也不多花 4G 流量。
- 车熄火时网站照常能打开：显示“车辆离线”和最后的数据，日志随时可下载、可直接在网页里回放。
- 不改动现有仪表盘程序。Linux 允许多个程序同时读 can0，互不影响。

## 目录

| 路径 | 内容 |
|---|---|
| `pi/cancore.py` | CAN 读取、candump 格式、报文解码（与网页回放用同一套规则） |
| `pi/speeduck_canlog.py` | 开机自动录日志：15 分钟一个文件，每秒落盘，压缩后放进 `outbox/` 等待上传 |
| `pi/speeduck_uplink.py` | 解码后按回报率推到服务器，接收回报率指令，上传录完的日志 |
| `pi/install.sh`、`pi/*.service` | 树莓派一键安装，装成两个开机服务 |
| `server/src/index.js` | Cloudflare 中转（Worker + Durable Object） |
| `server/public/index.html` | 遥测网页（单个文件）。地址后面加 `?demo` 可以看模拟数据 |
| `tools/sample_fault.log` | 一段带故障的示例 candump 日志，用于台架测试 |

## 一、部署 Cloudflare（在你的 Mac 上）

1. 注册 Cloudflare 免费账号。第一次用 Workers 时，控制台会让你给账号起一个 `workers.dev` 子域名，起一个就行。
2. 安装 Node.js 18 或以上：`brew install node`
3. 进入 `server` 文件夹，安装并登录：
   ```bash
   cd server
   npm install
   npx wrangler login            # 浏览器里点授权
   ```
4. 生成两个密钥（各运行一次，把输出记下来）：
   ```bash
   openssl rand -hex 16          # 作为 CAR_TOKEN：车上传数据用
   openssl rand -hex 16          # 作为 CONTROL_KEY：网页上改回报率用
   ```
   存到 Cloudflare：
   ```bash
   npx wrangler secret put CAR_TOKEN
   npx wrangler secret put CONTROL_KEY
   ```
5. 部署：
   ```bash
   npx wrangler deploy
   ```
   最后会打印网址，形如 `https://speeduck-telemetry.<你的子域名>.workers.dev`，打开就是遥测网页。

以后改了网页或中转代码，再运行一次 `npx wrangler deploy` 就行。

## 二、装到树莓派上

前提：树莓派能通过 4G 上网，can0 已经由你们现有的 `speeduck-can.service` 拉起。

```bash
scp -r pi pi@<树莓派IP>:~/speeduck-telemetry
ssh pi@<树莓派IP>
cd ~/speeduck-telemetry
sudo ./install.sh                     # 只装 CAN 记录（服务器还没部署时就可以先装）
sudo ./install.sh https://speeduck-telemetry.<你的子域名>.workers.dev <CAR_TOKEN>   # 服务器部署好后，开启上传
```

安装脚本会先打印现状：系统版本、can0 状态和波特率、已有的 speeduck 服务、是否已经有 candump 在跑。

查看运行情况：`journalctl -u speeduck-canlog -u speeduck-uplink -f`

日志存放在 `/var/lib/speeduck/logs/`：

- `live/`：正在录的文件。
- `outbox/`：录完、等待上传的文件。
- `sent/`：已上传的文件。磁盘剩余不足 500 MB 时，先删 `sent/` 里最旧的。

## 三、不接车先试（台架测试）

在任何装了 Python 3 和 `websockets` 的电脑上都能跑，用示例日志假装成车：

```bash
pip3 install websockets
python3 pi/speeduck_uplink.py --server https://speeduck-telemetry.<你的子域名>.workers.dev \
  --token <CAR_TOKEN> --logdir /tmp/speeduck --replay tools/sample_fault.log --loop --config /dev/null
```

本地开发时，可以不部署，直接在本机跑一个模拟的 Cloudflare 环境。它用 `server/.dev.vars` 里的测试密钥：

```bash
cd server && npx wrangler dev          # 网页在 http://localhost:8787
python3 pi/speeduck_uplink.py --server http://127.0.0.1:8787 --token dev-car-token \
  --logdir /tmp/speeduck --replay tools/sample_fault.log --loop --config /dev/null
```

## 四、网页上的用法

- **主页面**：默认是“温度与电池”，左侧是手动计圈和最高单体温度、电机温度、MCU 温度、最低单体电压、SOC 五项。在设置 → 左侧曲线里可以切换成“车速与功率”，选择会记在这台设备上。计圈可以点按钮，也可以按键盘 L。
- **改回报率**：设置 → 输入 `CONTROL_KEY` → 选 1/2/5/10 Hz。指令经服务器发给车，车确认后生效，并记在车上，重启后仍然保留。没有密钥的人只能看，不能改。
- **延迟**：取“车 ↔ 服务器往返的一半 + 服务器 ↔ 网页往返的一半”，不依赖树莓派的时钟。曲线的时间轴用服务器收到数据的时间，树莓派开机对时跳变也不会打乱曲线；顶栏的“主机时间”显示的是车上的时间。
- **日志**：日志面板会列出服务器上的日志，每条都可以“下载”（.log.gz）或直接“回放”。本地导入也支持 .gz。

## 五、流量和容量（估算）

**实时数据**：电芯数组每秒只发一次，其余字段按回报率发。按示例数据实测的消息大小估算，不含 TCP/TLS 开销：

| 回报率 | 每小时 |
|---|---|
| 1 Hz | 约 6 MB |
| 2 Hz（默认） | 约 8 MB |
| 5 Hz | 约 14 MB |
| 10 Hz | 约 25 MB |

**日志**：candump 文本压缩后约为原来的十分之一。总线每秒约 1000 帧时，每小时约 20 MB，这些也走 4G 上传。实际帧率以你们车上为准。

**服务器上的日志存储**：默认存在 Durable Object 自带的 SQLite 里，总量上限 900 MB，超出时自动删最旧的（可以在 `wrangler.jsonc` 里改 `LOG_QUOTA_MB`）。如果需要更大空间，可以改用 R2：按 `wrangler.jsonc` 里的注释打开即可，开通 R2 可能需要绑卡。

**免费额度**：Durable Objects 免费计划每天 10 万次请求；车上传的 WebSocket 消息按 20 条算 1 次。正常跑车远用不完，具体以 Cloudflare 官方定价页为准。

## 六、注意

- 网页目前**任何拿到网址的人都能看**，只有改设置需要密钥。如果只想让队员看，可以在 Cloudflare 控制台给这个网址加 Cloudflare Access（邮箱验证码登录）。这一项还没配置。
- 树莓派没有电池时钟，开机到联网对时之前录的文件，文件名里的时间可能不对。记录程序检测到时间跳变后会另起一个新文件，之后的文件名就正确了。
- **已在本地测过**：中转、网页、上传程序（使用树莓派系统自带的 websockets 10.4 版本）、日志上传/列表/下载/回放、改回报率、车断线和重连，以及用假 CAN 接口测试记录程序。
- **还没在真车上跑过**：直接从 can0 读报文那几行，测试环境没有 CAN 硬件。第一次装车时，请先看一眼 `journalctl` 有没有报错。
