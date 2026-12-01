# FS Dashboard 测试平台使用教程 (v23)

> 目标: 不碰真车, 用 GUI 调节车辆参数 → 编码成 CAN 报文发出 → 仪表盘实时显示,
> 快速验证解析/显示/故障逻辑。

---

## 0. 这套东西是什么

```
┌──────────────────────────────────────────────┐
│  test_bench  (测试平台 / CAN 模拟发送端)      │  ← 终端 1
│  GUI: 拖滑块调参数, 点开关切状态              │
│  5 个面板: MCU DRIVE / MCU FAULTS /          │
│           ELECTRICAL / BMS / VCU-DASH         │
└──────────────────┬───────────────────────────┘
                   │ 按 DBC 编码, 经 can1 发送 (20Hz)
┌──────────────────▼───────────────────────────┐
│  CAN 总线 (can1 ↔ can0 回环, 已接好)         │
└──────────────────┬───────────────────────────┘
                   │ can0
┌──────────────────▼───────────────────────────┐
│  dashboard  (仪表盘 / 解码显示端)             │  ← 终端 2
│  解码 → CarState 中间层 → v23 界面实时显示    │
└──────────────────────────────────────────────┘
```

一句话:**你在 test_bench 上调什么, 仪表盘上立刻看到什么。**

---

## 1. 前置条件

### 1.1 硬件接线 (2-CH CAN FD HAT 两块板子互联)
```
CAN0_H ←→ CAN1_H
CAN0_L ←→ CAN1_L
GND    ←→ GND
```

### 1.2 启动 CAN 接口 (每次开机后执行一次)
```bash
sudo ip link set can0 up type can bitrate 1000000 dbitrate 8000000 restart-ms 1000 fd on
sudo ip link set can1 up type can bitrate 1000000 dbitrate 8000000 restart-ms 1000 fd on
```
验证: `ip -details link show can0` 应显示 `state UP` 和 `ERROR-ACTIVE`。

### 1.3 编译 (一次性)
```bash
cd ~/Documents/fs_dashboard
make        # 产出 dashboard / test_bench / can_sim
```

---

## 2. 快速开始 (两条命令)

**终端 1 — 启动测试平台 (发送)**
```bash
cd ~/Documents/fs_dashboard
./test_bench --channel can1
```

**终端 2 — 启动仪表盘 (接收)**
```bash
cd ~/Documents/fs_dashboard
./dashboard --can --channel can0           # 窗口模式 (1920x1080)
./dashboard --can --channel can0 --fullscreen   # 全屏 (推荐上车用)
```
> **全屏**：`--fullscreen` 直接满屏；运行后按 **F11** 也能实时切换全屏/窗口。
> 仪表盘固定 1920×1080 逻辑分辨率并自动缩放, 非 16:9 屏幕也**不变形满屏** (留黑边)。

看到效果:
- 仪表盘底部状态栏出现 **LIVE** (绿色) + `RX ... 20/s` → 链路通了
- 默认参数下仪表盘应显示: 速度 ~12 km/h、BAT 35°C、INV 45°C、355V、10A、
  SOC 85%、状态灯 HV READY/MCU RDY/PRECHG 全亮

> 想连屏幕看真实界面: 去掉 `SDL_VIDEODRIVER=dummy` 直接跑即可 (有 HDMI 时)。
> 无头环境: `SDL_VIDEODRIVER=dummy timeout 5 ./dashboard --can --channel can0`
> 会输出 `dashboard_snapshot.bmp` 截图。

---

## 3. test_bench 界面详解 (5 个面板)

窗口 1600×920, 五个面板从左到右。每个滑块: 左=名称, 中=轨道(拖), 右=当前值。
每个开关: 点击切换 ON/OFF。

### 面板 1 — MCU DRIVE (电机驱动)
| 控件 | 范围 | 说明 | 发出报文 → 仪表盘显示 |
|------|------|------|----------------------|
| Motor | 1~4 | 模拟哪台电机 (四轮轮毂) | 切换 ID → 仪表盘自动跟随 |
| RPM | 0~12000 | 电机转速 | MCU2VCU1 → **速度数字** (rpm×0.012) + **RPM 纵条** |
| Torque | 0~1000 | 扭矩千分比 | MCU2VCU1 → 白框内 **75% 功率条** (黄绿) |
| Mode | 0~3 | 控制模式 | MCU2VCU1 (不直接显示) |
| ErrLv | 0~3 | 综合报警等级 | MCU2VCU1 → 影响 **HV READY** (ErrLv>0 熄灭) |
| MCU Ready | 开/关 | 控制器就绪 | MCU2VCU1 → 顶部 **MCU RDY** 灯 |
| Precharge | 开/关 | 预充电状态 | MCU2VCU1 → 顶部 **PRECHG** 灯 |
| Selfcheck | 开/关 | 自检状态 | MCU2VCU1 (不直接显示) |

### 面板 2 — MCU FAULTS (电机控制器 8 种故障)
| 开关 | 含义 | 仪表盘效果 |
|------|------|-----------|
| RS Resolver | 旋变故障 | 底部 **RS** 红灯 |
| OC OverCurr | 过流 | 底部 **OC** 红灯 |
| OV OverVolt | 过压 | 底部 **OV** 红灯 |
| 12V LowV | 12V/24V 异常 | 底部 **12V** 红灯 |
| UV UnderVolt | 欠压 | 底部 **UV** 红灯 |
| OP OverPwr | 功率过载 | 底部 **OP** 红灯 |
| MT MCU Hot | 控制器过温 | 底部 **MT** 红灯 |
| IT Mot Hot | 电机过温 | 底部 **IT** 红灯 |

> 任何一个故障打开 → 该故障灯亮红 + **HV READY 熄灭** (安全逻辑, 符合实车)。

### 面板 3 — ELECTRICAL (温度与电气)
| 滑块 | 范围 | 说明 | 仪表盘显示 |
|------|------|------|-----------|
| MCU Temp C | -50~200 | 控制器温度 | 右上 **INV** 温度 (色变: <60 绿 / <80 黄 / ≥80 红) |
| Mot Temp C | -50~200 | 电机温度 | 左上 **BAT** 温度 (同样色变) |
| Bus Volt V | 0~1000 | 母线电压 | 右侧面板 **VOLTS** |
| DC Cur A | -400~400 | 直流电流 | 右侧面板 **AMPS** |
| AC Cur A | -400~400 | 交流电流 | (计算功率用) |

### 面板 4 — BMS (电池)
| 控件 | 范围 | 说明 | 仪表盘显示 |
|------|------|------|-----------|
| SOC % | 0~100 | 电量 | 底部 **SOC 双条 + 百分比** (色变: >50 绿 / >20 黄 / ≤20 红) |
| SOH % | 0~100 | 健康度 | (记录, 暂不显示) |
| Pack V | 0~1000 | 电池组电压 | (记录) |
| Pack I A | -400~400 | 电池电流 | (记录) |
| Max Temp C | -50~100 | 最高温度 | (记录) |
| BMS OverTemp / UnderV / OverV / CommErr | 开关 | 4 种 BMS 故障 | (记录, 后续可扩展显示) |

### 面板 5 — VCU / DASH (车辆状态与下行指令)
| 控件 | 范围 | 说明 | 仪表盘显示 |
|------|------|------|-----------|
| Brake bar | 0~60 | 制动压力 | 右侧面板 **BRAKE** (bar) |
| Sector1 s / Sector2 s | 0~60 | 赛段时间 | 白框内 **S1 / S2 色块** |
| BSPD Fault | 开/关 | BSPD 故障 | 底部 **BSPD** 红灯 + HV READY 熄灭 |
| SpdLimit | 0~12000 | 转速限制 | VCU2MCU1 (下行, 不显示) |
| TrqCmd | 0~1000 | 扭矩指令 | VCU2MCU1 (下行, 不显示) |
| CtrlMode / Gear | 0~3 | 控制模式/档位 | VCU2MCU1 (下行, 不显示) |

### 底部状态栏
```
TX: can1 | M1 | 1234 frames | 20 Hz | SENDING        [QUIT]
```
- `SENDING` = 正在发报文
- `PAUSED` = 空格暂停
- `PREVIEW (no CAN)` = 打不开通道 (接口没 up), 只预览不发送
- 右下角 **红色 QUIT 按钮** = 退出 (不用去终端找 Ctrl+C)

> ⚠️ **单实例保护**: test_bench 只允许开一个。重复启动会被拒绝并提示
> `pkill -f test_bench`。因为如果同时多个实例发报文, 总线永远有数据,
> 仪表盘就永远看不到 NO DATA。

---

## 4. 操作方式

| 操作 | 效果 |
|------|------|
| 鼠标左键**拖动滑块** | 连续调数值, 松开后按该值发送 |
| 鼠标左键**点击轨道** | 滑块跳到点击位置 |
| 鼠标左键**点击开关** | 切换 ON/OFF |
| 点击右下角 **QUIT** | 退出 test_bench (或按 ESC) |
| **空格** | 暂停/恢复发送 |
| **ESC** | 退出 |

> 所有调节**即时生效**: 每帧 (默认 20Hz) 都按当前 GUI 值重新编码发送。

---

## 5. 实战场景 (照着试)

### 场景 A: 测故障报警
1. 面板 2 打开 `OC OverCurr`
2. 看仪表盘 → 底部 **OC** 灯变红 + **HV READY** 熄灭
3. 再开 `MT MCU Hot` → **MT** 灯也红
4. 关掉两个 → 灯灭, HV READY 恢复

### 场景 B: 测温度色变
1. 面板 3 把 `MCU Temp C` 拉到 70 → 右上 INV 变**黄**
2. 拉到 90 → 变**红**
3. 同样试 `Mot Temp C` (左上 BAT)

### 场景 C: 测低电量
1. 面板 4 把 `SOC %` 拉到 15 → 底部 SOC 条变**红**
2. 拉到 60 → 变**绿**

### 场景 D: 测 BSPD + 制动
1. 面板 5 打开 `BSPD Fault` → 底部 **BSPD** 红灯 + HV READY 熄灭
2. 拉 `Brake bar` 到 30 → 右侧面板 **BRAKE 30 bar**
3. 关 BSPD → HV READY 恢复

### 场景 E: 测转速/车速
1. 面板 1 拉 `RPM` 到 8000 → 白框大速度变 ~96 km/h, RPM 纵条接近顶
2. 拉到 3600 以上 → RPM 纵条进入**红色红线区**

### 场景 F: 测四电机切换
1. 面板 1 `Motor` 拨到 2 → 仪表盘底部状态栏 `M2`, 数据来自电机 2 的 ID
2. 拨回 1 → 回到 M1
> 因为 test_bench 每次只发一台电机, 用 Motor 选择要模拟的电机。

### 场景 G: 测赛段计时
1. 面板 5 设 `Sector1 s`=15.25 → 白框 **S1 15.25** 色块更新
2. 设 `Sector2 s`=16.5 → S2 更新

### 场景 H: 暂停发送 (模拟断连)
1. 按**空格** → 仪表盘 1 秒后顶部出现**闪烁红色横幅 "NO DATA — CAN BUS LOST"** (醒目标志, 数据断连)
2. 再按空格恢复 → 横幅消失, 变回 LIVE

---

## 6. 报文速查 (test_bench 发了什么)

| 报文 | 通道 | 频率 | 内容 |
|------|------|------|------|
| MCU2VCU1 `0CFE7CEF` | can1→can0 | 20Hz | 转速/扭矩/模式/就绪/预充/8故障/ErrLv |
| MCU2VCU2 `0CFEEEEF` | can1→can0 | 20Hz | MCU温度/电机温度/母线电压/交直流电流 |
| BMS2VCU `18FF50E5` | can1→can0 | 20Hz | SOC/SOH/电池电压/电流/最高温度/BMS故障 |
| VCU2DASH `18FFD1E5` | can1→can0 | 20Hz | BSPD/制动压力/赛段1-2 |
| VCU2MCU1 `08BC3CA1` | can1→can0 | 20Hz | 转速限制/扭矩指令/控制模式/档位 |

抓包核对: `candump can0 -L`

---

## 7. 常见问题

| 现象 | 原因 / 处理 |
|------|------------|
| 仪表盘底部 `NO DATA` (红) | can0 没收到帧: 检查接口 up、接线 L-L/H-H、test_bench 是否 SENDING |
| **NO DATA 一直不出现** | **多半是残留的 test_bench 还在发!** 执行 `pgrep -af test_bench` 查看, 用 `pkill -f test_bench` 全部清掉再试 |
| **启动 test_bench 提示已有实例** | 单实例保护生效: 先 `pkill -f test_bench` 再启动 |
| test_bench 显示 `PREVIEW (no CAN)` | 通道打不开: 先执行第 1.2 节 `ip link set can1 up ...` |
| 速度一直是 0 | RPM 滑块没动 / 在 0 |
| 调了温度没反应 | 确认改的是对应滑块 (MCU Temp→INV, Mot Temp→BAT) |
| HV READY 一直灭 | 有故障位开着 / ErrLv>0 / Ready 或 Precharge 关着 |
| 重启后接口没了 | 每次开机需重新 `ip link set ... up` (或配 systemd) |

---

## 8. 其他工具对比

| 工具 | 用途 |
|------|------|
| **test_bench** | 手动交互模拟 (本教程主角), GUI 调参 |
| **can_sim** | 自动行驶循环模拟 (转速/扭矩/温度自动跑), 适合跑长时段/演示 |
| **candump** | 抓原始报文核对字节 |

---

## 9. test_bench 命令行选项

```bash
./test_bench --channel can1      # 指定发送通道 (默认 can1)
./test_bench --motor 2           # 默认模拟电机号 (默认 1)
./test_bench --snapshot          # 启动后保存一帧 GUI 截图 test_bench_snapshot.bmp
./test_bench --help
```
