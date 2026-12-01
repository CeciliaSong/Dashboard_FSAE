# FS Dashboard — CAN 实时数据接入指南

> 让仪表盘读取车辆 (MH1000 MCU ×4 / RapidECU_U3 VCU) 的真实 CAN 数据。
> 配套文档: [`ECU_MCU_SUMMARY.md`](ECU_MCU_SUMMARY.md) (DBC 定义) / [`HARDWARE_SUMMARY.md`](HARDWARE_SUMMARY.md) (硬件接线)

## ⭐ 版本说明 (推荐 C++ 版)

| 版本 | 技术栈 | 用途 |
|------|--------|------|
| **C++ (推荐, 车上部署)** | SDL2 + SDL2_ttf + SocketCAN | 单个二进制, 零第三方运行时依赖, 低延迟, systemd 自启 |
| Python (原型/调试) | Pygame + python-can | 快速改 UI / 验证协议, 两版解析字节级一致 |

两版共用同一套 DBC 定义, 报文解析结果完全一致 (均有独立自测)。

## 文件结构

| 文件 | 作用 |
|------|------|
| `can_protocol.h/.cpp` | **解析核心 (C++)**: DBC 解码/编码, `-DSELF_TEST` 自测 |
| `car_state.h/.cpp` | **中间软件层 (C++)**: 车辆状态聚合/电机仲裁/派生计算/故障诊断/数据新鲜度/CSV 日志 |
| `dashboard.cpp` | **显示层 (C++)/SDL2**: 复刻 dashboard.py v23 布局; 内含 CAN 读取层 (CanBridge) |
| `test_bench.cpp` | **测试平台 (C++)/SDL2**: 交互式 GUI 调节参数 → 编码成 MCU/VCU/BMS 报文发送 |
| `car_state_test.cpp` | 中间层单元测试 (无硬件) |
| `can_sim.cpp` | **报文模拟器 (C++)**: 按 DBC 编码发包 |
| `can_protocol.py` | 同定义 Python 版 (原型) |
| `can_bridge.py` | Python 版数据桥 (相当于 car_state 的轻量版) |
| `can_sim.py` | Python 版模拟器 |
| `dashboard.py` | Python 版仪表盘 |
| `test_can_chain.py` | Python 版链路集成测试 |
| `Makefile` | C++ 构建 (`make` / `make test` / `make clean`) |
| `GPIO_CONFIG.md` | **GPIO 接线总表** (CAN HAT/SIM7600/VRU620 引脚分配与冲突) |
| `LAP_TIMER_GUIDE.md` | **GPS 自动记圈器使用指南** (SIM7600, 含 1Hz 限制与插值方案) |
| `TESTBENCH_GUIDE.md` | **测试平台使用教程** (test_bench GUI 调参) |

## 架构: 三层分离 (C++)

```
┌─────────────────────────────────────────────────────┐
│ CAN 读取层  CanBridge (dashboard.cpp 内)            │
│   SocketCAN 收帧 → EFF 掩码 → 按 ID 解码 → 转发     │
└──────────────────────┬──────────────────────────────┘
                       │ onMcuStatus / onMcuAnalog / onFrameRx
┌──────────────────────▼──────────────────────────────┐
│ 中间层  CarState (car_state.h/.cpp)                 │
│   多电机状态聚合 · 电机仲裁(自动/固定) ·            │
│   rpm→km/h · V×A→kW · HV READY · 故障诊断 ·        │
│   数据新鲜度(age/data_alive) · CSV 日志             │
└──────────────────────┬──────────────────────────────┘
                       │ snapshot() (线程安全只读快照)
┌──────────────────────▼──────────────────────────────┐
│ 显示层  SDL2 渲染 (dashboard.cpp 内)                │
│   只读 CarSnapshot → 仪表盘绘制 (v23 布局)          │
└─────────────────────────────────────────────────────┘
```

**为什么拆中间层**: CAN 线程只负责"读到什么", 显示层只负责"画什么", 中间层统一
处理"意味着什么" (选哪个电机、换算、诊断、多久没数据), 职责清晰、可独立测试
(`make test` 含 `car_state_test`)、方便日后加 BMS/传感器数据源。

> 日志: 在代码里调用 `carState.openLog("log.csv")` 即按帧追加 CSV (时间/电机/
> 报文/全部信号), 赛道后可做数据分析。 |

## ⭐ 测试平台 (Test Bench)

无需整车即可调试: **一路 CAN 模拟车辆发送, 另一路 CAN 让仪表盘实时显示**。
接线保持 L-L / H-H 互联即可:

```bash
# 终端 1: 测试平台 — 发送到 can1 (GUI 调节参数)
./test_bench --channel can1

# 终端 2: 仪表盘 — 监听 can0
./dashboard --can --channel can0
```

操作: **拖动滑块**调数值, **点击开关**切换状态; 空格=暂停发送, ESC=退出。

可调参数 (全部实时编码发送):

| 面板 | 参数 | 报文 |
|------|------|------|
| MCU DRIVE | 电机号/转速/扭矩/模式/就绪/预充/自检/报警等级 | MCU2VCU1 |
| MCU FAULTS | 8 个故障位开关 (旋变/过流/过压/12V/欠压/过功率/双过温) | MCU2VCU1 |
| ELECTRICAL | MCU温度/电机温度/母线电压/直流/交流电流 | MCU2VCU2 |
| BMS | SOC/SOH/电池电压/电流/最高温度/4个BMS故障 | BMS2VCU |
| VCU/DASH | 制动压力/赛段1/2/BSPD/转速限制/扭矩指令/模式/档位 | VCU2DASH + VCU2MCU1 |

> 扩展报文 (实车 DBC 未知, 占位): `BMS2VCU` `0x18FF50E5`, `VCU2DASH` `0x18FFD1E5`。
> 拿到实车 DBC 后只需改 `can_protocol.h` 顶部的 ID 与位域即可。
> `./test_bench --snapshot` 可保存一帧 GUI 截图便于分享。

## 1. 构建 (C++)

```bash
sudo apt install libsdl2-dev libsdl2-ttf-dev   # 一次性
cd ~/Documents/fs_dashboard && make            # 产出 dashboard / can_sim / can_protocol_test
make test                                      # 解析核心自测
```

## 1. 硬件接线 (2-CH CAN FD HAT)

| 信号 | 树莓派 BCM | 说明 |
|------|-----------|------|
| CAN0_CS | CE0 (GPIO8) | SPI0-0, 中断 GPIO25 |
| CAN1_CS | SPI1_CE0 (GPIO18) | SPI1-0, 中断 GPIO24 |
| CAN0_H/L | — | 接车辆 CAN 总线 (或与 CAN1 互连做回环测试) |

`/boot/firmware/config.txt` (Pi3 为 `/boot/config.txt`):

```
dtparam=spi=on
dtoverlay=spi1-3cs
dtoverlay=mcp251xfd,spi1-0,interrupt=24
dtoverlay=mcp251xfd,spi0-0,interrupt=25
```

## 2. 启动 CAN 接口

```bash
# ⚠️ 波特率选择 (已核实整车总线, 见 ECU_MCU_SUMMARY.md §3.1):
#   测试台/回环 (两块 HAT 互联): 用 1Mbps FD (与 canfd_waveshare_test.sh 一致)
sudo ip link set can0 up type can bitrate 1000000 dbitrate 8000000 restart-ms 1000 berr-reporting on fd on
sudo ip link set can1 up type can bitrate 1000000 dbitrate 8000000 restart-ms 1000 berr-reporting on fd on

#   上车实车 (MCU/BMS 均 J1939 250kbps): 用 250kbps, 无 FD
# sudo ip link set can0 up type can bitrate 250000 restart-ms 1000 berr-reporting on
# sudo ip link set can1 up type can bitrate 250000 restart-ms 1000 berr-reporting on

sudo ip link set can0 txqueuelen 65536
sudo ip link set can1 txqueuelen 65536
```

> 自检脚本: `~/canfd_waveshare_test.sh` (can1 发包 → can0 收包回环测试)。
> ⚠️ 每次**重启后需重新执行**上面的 up 命令。
> ⚠️ **上车前用 250kbps 做一次回环自检** (`BITRATE=250000 DBITRATE=250000 sudo ./canfd_waveshare_test.sh`),
>   确认波特率与整车一致后再接总线。

## 3. 运行仪表盘

```bash
# C++ 版 (推荐)
./dashboard                       # DEMO 模式
./dashboard --can                 # 实时模式 (默认监听 can0+can1, 自动选电机)
./dashboard --can --channel can0 --motor 1 --kmh-per-rpm 0.012
./dashboard --can --fullscreen    # 全屏 (上车用)

# Python 版 (原型)
python3 dashboard.py --can
```

| 参数 | 默认 | 说明 |
|------|------|------|
| `--can` | 关 | 启用 CAN 实时模式 |
| `--channel` | `can0,can1` | 监听通道, 逗号分隔 |
| `--motor` | `0` | 电机号 1~4; `0` = 自动选择最新活跃的电机 (四轮轮毂) |
| `--kmh-per-rpm` | `0.012` | 转速→车速系数, **上车前必须按轮径/减速比标定** |
| `--demo` / `--fullscreen` | — | 强制 DEMO / 全屏 (仅 C++) |

底部状态栏: `LIVE M1 RX 1234 20/s` = 实时模式 / 当前电机 / 累计帧数 / 帧速率;
`NO DATA`(红) = 通道开着但收不到帧; `DEMO` = 演示模式。
按键 `空格` 可在 DEMO/LIVE 间切换 (调试用)。

## 4. 无整车时离线验证 (模拟器 + 回环)

物理上把 `CAN0_H↔CAN1_H、CAN0_L↔CAN1_L、GND↔GND` 互联, 然后:

```bash
# 终端 1: 模拟电机 1 按真实 DBC 编码发包 (20Hz, 含行驶循环)
./can_sim --channel can1 --motor 1          # C++
# 或: python3 can_sim.py --channel can1 --motor 1

# 终端 2: 仪表盘监听另一通道
./dashboard --can --channel can0            # C++
# 或: python3 dashboard.py --can --channel can0

# 故障注入验证报警显示
./can_sim --channel can1 --motor 1 --faults
```

同时可用 `candump can0 -x` 对照原始字节验证解析。

> 无 CAN 硬件时验证渲染: `SDL_VIDEODRIVER=dummy timeout 3 ./dashboard`
> 会输出 `dashboard_snapshot.bmp` 渲染快照 (C++)。

## 5. 报文速查 (电机 1, 扩展帧, 8 字节)

| 报文 | CAN ID (线上真实) | 关键信号 (Intel 小端) |
|------|------------------|----------------------|
| MCU2VCU1 | `0x0CFE7CEF` | Speed×0.5-10000 (bit0,16位) / Torque (bit16,16位) / Mode (bit32) / Ready (bit40) / Precharge (bit41) / 8 故障位 (bit42~49) / Error_All (bit56,2位) |
| MCU2VCU2 | `0x0CFEEEEF` | MCU_Temp (bit0, 8位, -50) / Motor_Temp (bit8, -50) / Voltage×0.1 (bit16,16位) / DC_Current×0.1-1600 (bit32) / AC_Current (bit48) |
| VCU2MCU1 | `0x08BC3CA1` | Speed_Limit (bit0) / Torque_Control (bit16) / Control_mode (bit32) / Gear (bit40,2位) |

> ⚠️ **ID 实测修正 (2026-08-04 回环实测)**: 原 DBC 中的 `0x8CFE7CEF` 等 ID
> 超出 29 位扩展帧上限 `0x1FFFFFFF` (32 位打包, 高位为扩展帧标志位)。CAN
> 控制器收发时自动截断为低 29 位, 线上真实 ID 为 `0x0CFE7CEF` 等。
> `cansend 8CFE7CEF#...` 发出去会被截断为 `0CFE7CEF`, 且 `candump` 收到
> 的帧 ID 自带 `CAN_EFF_FLAG` 标志位, 解析时必须 `& CAN_EFF_MASK` 掩码。

电机 2~4 的 ID 见 `can_protocol.h/.py` 顶部 (或 `make test` / `python3 can_protocol.py` 打印)。

## 6. 故障位 → 仪表盘映射

| 仪表盘字段 | DBC 信号 | 含义 |
|-----------|---------|------|
| `frs` | Resolve_Error | 旋变故障 |
| `foc` | OverCurrent_error | 过流 |
| `fov` | OverVoltage_error | 过压 |
| `f12` | 12V_error | 12V/24V 异常 |
| `fuv` | LowVoltage_error | 欠压 |
| `fop` | OverPower_error | 功率过载 |
| `fmt` | MCU_Temp_error | 控制器过温 |
| `fit` | MotorTemp_error | 电机过温 |

`HV READY` 灯 = `MCU_Ready ∧ Precharge ∧ Error_All==0`。

## 7. 标定 `--kmh-per-rpm`

车速 = 电机转速 × 系数。系数由传动比与轮径决定:

```
系数 = 车轮周长(m) × 60 / (减速比 × 1000)
例: 周长 1.3m、减速比 6.5 → 1.3×60/(6.5×1000) = 0.012
```

推荐做法: 实车推车或滚阻台测试, 对比 GPS (SIM7600) 速度校正。

## 8. 故障排查

| 现象 | 原因 / 处理 |
|------|------------|
| `[CAN] 启动失败: 无法打开任何 CAN 通道` | 接口未 up 或覆盖层未生效 → 重启后执行第 2 节命令 |
| `NO DATA` (红) | 总线通但没收到 DBC ID: 用 `candump can0` 看原始帧, 确认 ID/波特率 |
| 收得到帧但不解析 | 报文不是扩展帧或长度≠8 → 检查对方配置 |
| 只有 M1 有数据 | 轮毂电机未全部上电, 属正常 (自动切换电机显示) |
| DEMO 数据跳动 | 处于 DEMO 模式, 按空格或检查 `--can` 是否生效 |

## 9. 自测

```bash
make test                         # C++ 解析核心 (已知字节向量 + 编解码往返)
python3 can_protocol.py           # Python 版同等自测
python3 test_can_chain.py         # Python 版链路集成 (编解码→桥→仪表盘数据)
```

## 10. systemd 开机自启 (车上部署, C++)

`/etc/systemd/system/fs-dashboard.service`:

```ini
[Unit]
Description=FS Dashboard (CAN)
After=network.target

[Service]
User=pi
WorkingDirectory=/home/pi/fs_dashboard
ExecStart=/home/pi/fs_dashboard/dashboard --can --fullscreen
Restart=on-failure

[Install]
WantedBy=multi-user.target
```

```bash
sudo systemctl enable --now fs-dashboard
```

> 注意: 需在启动前保证 can0/can1 已 up (见第 2 节), 可用
> `ExecStartPre=/usr/sbin/ip link set can0 up type can ...` 或独立 systemd 服务。
