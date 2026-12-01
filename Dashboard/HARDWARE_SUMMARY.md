# FS Dashboard - 硬件模块资料归纳

> 项目：大学生方程式赛车仪表盘
> 平台：Pi5 (开发) → Pi3 (最终部署)
> 日期：2026-07-13

---

## 📦 模块概览

| 模块 | 用途 | 链接 |
|------|------|------|
| **2-CH CAN FD HAT** | CAN总线通信，读取VCU/BMS/MCU数据 | [Waveshare Wiki](https://www.waveshare.net/wiki/2-CH_CAN_FD_HAT) |
| **SIM7600CE 4G HAT** | 4G联网 + GPS/北斗定位 + 短信 | [Waveshare Wiki](https://www.waveshare.net/wiki/SIM7600CE_4G_HAT) |
| **HDMI 高亮屏 (2000nit)** | 仪表盘显示 | 用户定制 |

---

## 🔌 1. 2-CH CAN FD HAT 核心要点

### 硬件规格
- **CAN控制器**: MCP2518FD (支持 CAN FD 和 CAN 2.0)
- **通道数**: 2路独立CAN (CAN0 / CAN1)
- **输入电压**: 8~28V (可通过DC口给Pi供电)
- **逻辑电压**: 跳帽选择 3.3V / 5V (Pi用3.3V)
- **SPI时钟**: 最高20MHz
- **CAN仲裁速率**: 最高1Mbps
- **CAN数据速率**: 最高8Mbps (CAN FD)

### 接口定义 (默认双SPI模式)

| 信号 | BCM引脚 | 功能 |
|------|---------|------|
| CAN0_CS | CE0 (GPIO8) | CAN0 片选 (SPI0-0) |
| CAN0_INT | GPIO25 | CAN0 中断 |
| CAN1_CS | SPI1_CE0 (GPIO18) | CAN1 片选 (SPI1-0) |
| CAN1_INT | GPIO24 | CAN1 中断 |
| MISO/MOSI/SCK | SPI0默认 | 共用SPI总线 |

### 驱动安装 (新版本 Rev2.1+)
在 `/boot/firmware/config.txt` 添加：
```
dtparam=spi=on
dtoverlay=spi1-3cs
dtoverlay=mcp251xfd,spi1-0,interrupt=24
dtoverlay=mcp251xfd,spi0-0,interrupt=25
```

### 启动CAN
```bash
sudo ip link set can0 up type can bitrate 1000000 dbitrate 8000000 restart-ms 1000 berr-reporting on fd on
sudo ip link set can1 up type can bitrate 1000000 dbitrate 8000000 restart-ms 1000 berr-reporting on fd on
```

### Python 依赖
```bash
sudo pip3 install python-can spidev
```

### 示例代码关键点 (python-can 4.x)
```python
import can
can0 = can.interface.Bus(channel='can0', bustype='socketcan')
msg = can.Message(is_extended_id=False, arbitration_id=0x123, data=[0,1,2,3,4,5,6,7])
can0.send(msg)
received = can0.recv(10.0)
```

### ⚠️ Pi3 兼容性
- 驱动基于内核设备树覆盖层 (`mcp251xfd`)，Pi3 也完全支持
- Pi3 同样使用 SPI0 和 SPI1，接口定义不变
- 在 Pi3 上 config.txt 路径可能是 `/boot/config.txt` (非 `/boot/firmware/config.txt`)
- 新旧Pi都使用 `python-can` + `socketcan` 接口，代码完全兼容

### 已知问题
- **Trixie系统可能无法通信** → 需使用2026年4月后镜像或降级Bookworm (当前系统是Trixie 13，可能需要注意)
- 内核6.6.51+ 有 CAN FD 段错误bug → 当前内核6.12.62 可能受影响，需关注
- 固定设备号规则在Pi5上路径不同：`/devices/platform/axi/*/spi0.0/net/can?`

---

## 📡 2. SIM7600CE 4G HAT 核心要点

### 硬件规格
- **4G LTE Cat-4**: 150Mbps↓ / 50Mbps↑
- **3G**: HSPA+ 42Mbps↓
- **2G**: GSM/GPRS/EDGE
- **定位**: GPS/北斗/GLONASS (需接GNSS天线)
- **接口**: 40PIN GPIO + USB + UART
- **SIM卡**: 标准大卡 (1.8V/3V兼容)
- **工作电流**: ~150mA (联网后)

### 树莓派引脚连接

| SIM7600 | Pi (BCM) |
|---------|----------|
| 5V | 5V |
| GND | GND |
| TXD | RXD (GPIO15) |
| RXD | TXD (GPIO14) |
| PWR | GPIO6 |
| FLIGHTMODE | GPIO4 |

### Pi5 串口配置
```bash
# raspi-config -> Interfacing Options -> Serial -> 关调试 开硬件串口
sudo raspi-config
# config.txt 添加:
enable_uart=1
# Pi5 串口设备号: /dev/ttyAMA0
```

### Linux下ttyUSB端口功能
| 设备 | 功能 |
|------|------|
| ttyUSB0 | DIAG (调试) |
| ttyUSB1 | NMEA (GPS数据输出) |
| ttyUSB2 | AT指令 |
| ttyUSB3 | Modem (PPP拨号) |
| ttyUSB4 | Audio |

> 注：模块通过 **USB口** 连接Pi时才会出现ttyUSB*设备，仅通过GPIO串口连接则只有 `/dev/ttyAMA0`

### 核心AT指令

| 功能 | 指令 |
|------|------|
| 测试通信 | `AT` |
| 信号质量 | `AT+CSQ` |
| SIM卡状态 | `AT+CPIN?` |
| 网络注册 | `AT+CREG?` |
| 查询运营商 | `AT+COPS?` |
| 打开GPS | `AT+CGPS=1,1` (1=GPS+北斗混合) |
| GPS状态/卫星数 | `AT+CGPS?` / `AT+CGNSSINFO` (第5字段=卫星数) |
| 获取GPS信息 | `AT+CGPSINFO` |
| 4G上网 (RNDIS) | `AT+CUSBPIDSWITCH=9011,1,1` |
| 查询APN | `AT+CGDCONT?` |

### ⚠️ 实测要点 (2026-08-12, GPIO 串口方式)

| 项目 | 实测结果 |
|------|---------|
| GPIO 串口开机 | ✅ GPIO6 拉高 2s 开机 (Pi5 GPIO 编号需 +512: GPIO6→gpio518) |
| 模块识别 | ✅ `SIMCOM_SIM7600CE-T` (M22_V2.0.2) |
| 串口 AT | ✅ `/dev/ttyAMA0` @115200 正常响应 |
| GPS 采样频率 | ⚠️ **固定 1Hz**, `AT+CGPSRATE` 不支持 (M22 固件) |
| GPS 定位 | 不依赖 SIM 卡 (独立功能); 需 GNSS 天线 + 室外 |
| 与 CAN HAT 共存 | ✅ 无冲突: SIM7600 用 GPIO14/15/6/4, CAN HAT 用 SPI (GPIO8/25/18/24) |

> Pi5 GPIO 编号: 40pin 逻辑号 (如 GPIO6) ≠ sysfs 编号 (512+6=518), 操作 sysfs 时注意。
> GPS 1Hz 对记圈的影响与插值补偿方案见 `LAP_TIMER_GUIDE.md`。

### 4G上网方式 (Pi上)
1. **RNDIS拨号** (推荐，最快): `AT+CUSBPIDSWITCH=9011,1,1` → 出现 usb0 网卡
2. **PPPD拨号** (串口): 通过ttyUSB3 modem口
3. **NDIS拨号** (Windows风格)

### GPS定位
```bash
# 打开GPS (需接GNSS天线, 室外)
AT+CGPS=1
# 获取位置
AT+CGPSINFO
```

### ⚠️ Pi3 兼容性
- 40PIN GPIO完全兼容，直接插
- Pi3 串口设备号为 `/dev/ttyS0`
- USB连接方式在所有Pi上工作方式一致
- Python示例使用 `pyserial`，双平台通用

### 关键注意事项
- 天线必须先接再上电 (MAIN天线必接, GNSS天线可选)
- 新版本默认上电自动开机 (跳帽设置)
- 物联网卡可能有限制 (IMEI绑定)，测试先用普通手机卡
- 不接USB则只能通过UART发AT指令，无法高速上网

---

## ✅ 当前 Pi5 环境就绪度

| 项目 | 状态 | 备注 |
|------|------|------|
| SPI 接口 | ✅ 已开启 | `spidev` 模块已加载 |
| I2C 接口 | ✅ 已开启 | 3条总线可用 |
| UART | ✅ 已开启 | `/dev/serial0 -> ttyAMA10` |
| python-can | ⚠️ 未安装 | 需 `pip3 install python-can` |
| spidev | ❌ 未安装 | 需 `pip3 install spidev` |
| pyserial | ⚠️ 未安装 | 4G HAT 需要 |
| can-utils | ❌ 未安装 | 需 `apt install can-utils` |
| 7z | ✅ 已安装 | 可解压demo |
| 编译工具链 | ✅ | build-essential, gcc, cmake |

---

## 📥 已下载资源
- `waveshare_demos/2-CH-CAN-FD-HAT-Demo.7z` - CAN FD HAT 官方C/Python示例
- `waveshare_demos/SIM7600X-4G-HAT-Demo.7z` - SIM7600 4G HAT 官方C/Python示例

---

## 🧠 架构思路初稿

```
┌─────────────────────────────────────────┐
│             HDMI 高亮屏 (2000nit)         │
└──────────────────┬──────────────────────┘
                   │ HDMI
┌──────────────────┴──────────────────────┐
│         Pi5 / Pi3 (Python 仪表盘)        │
│                                          │
│  ┌─────────────┐  ┌──────────────────┐  │
│  │ CAN Listener │  │ Dashboard Render │  │
│  │ (python-can) │  │ (Pygame/SDL2)    │  │
│  └──────┬──────┘  └────────┬─────────┘  │
│         │                  │             │
│  ┌──────┴──────┐           │             │
│  │  共享数据    │           │             │
│  │  (队列/变量) │           │             │
│  └─────────────┘           │             │
└──────────────────┬─────────┘             │
                   │                       │
┌──────────────────┴──────────────────────┐
│   2-CH CAN FD HAT  ← CAN Bus ← VCU/BMS  │
│   SIM7600CE 4G HAT (联网+GPS+定位)       │
└─────────────────────────────────────────┘
```

---
*文档生成于 2026-07-13*
