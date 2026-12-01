# FS Dashboard — GPIO 配置与接线总表 (Pi5)

> 实测日期: 2026-08-12。Pi5 的 sysfs GPIO 编号 = 40pin 逻辑号 + 512。

## 1. 引脚占用全景

| GPIO (40pin) | sysfs 编号 | 功能 | 设备 | 状态 |
|--------------|-----------|------|------|------|
| GPIO8 | 520 | SPI0_CE0 | **CAN0** (mcp251xfd) | ✅ 已用 |
| GPIO9/10/11 | 521/522/523 | SPI0 MISO/MOSI/SCLK | CAN0 共用总线 | ✅ 已用 |
| GPIO25 | 537 | SPI0 中断 | **CAN0** INT | ✅ 已用 |
| GPIO18 | 530 | SPI1_CE0 | **CAN1** (mcp251xfd) | ✅ 已用 |
| GPIO19/20/21 | 531/532/533 | SPI1 MISO/MOSI/SCLK | CAN1 共用总线 | ✅ 已用 |
| GPIO24 | 536 | SPI1 中断 | **CAN1** INT | ✅ 已用 |
| GPIO14 | 526 | UART0 TXD | **空闲** → SIM7600 RXD / VRU620 RX | ✅ 可用 |
| GPIO15 | 527 | UART0 RXD | **空闲** → SIM7600 TXD / VRU620 TX | ✅ 可用 |
| GPIO6 | 518 | — | 空闲 → SIM7600 PWR | ✅ 可用 |
| GPIO4 | 516 | — | 空闲 → SIM7600 FLIGHTMODE | ✅ 可用 |
| GPIO2/3 | 514/515 | I2C | I2C 总线 (imu 等) | ✅ 可用 |

## 2. config.txt 配置 (当前已生效)

```ini
dtparam=spi=on
dtparam=uart0=on
dtoverlay=spi1-3cs
dtoverlay=mcp251xfd,spi1-0,interrupt=24
dtoverlay=mcp251xfd,spi0-0,interrupt=25
```

- `ttyAMA0` = UART0 (GPIO14/15), 空闲可用
- `ttyAMA10` = console 串口 (勿用)

## 3. 设备接线

### CAN HAT (已装)
```
CAN0: spi0-0 (CS=GPIO8, INT=GPIO25)
CAN1: spi1-0 (CS=GPIO18, INT=GPIO24)
```

### SIM7600CE 4G/GPS (GPIO 串口方式)
| SIM7600 | Pi (BCM) |
|---------|----------|
| 5V / GND | 5V / GND |
| TXD | GPIO15 (RXD) |
| RXD | GPIO14 (TXD) |
| PWR | GPIO6 |
| FLIGHTMODE | GPIO4 |

### VRU620 惯导 (UART 方案, 规划)
| VRU620 | Pi (BCM) |
|--------|----------|
| USART2_TX (pin2) | GPIO15 (RXD) |
| USART2_RX (pin3) | GPIO14 (TXD) |
| D3.3/A3.3 | 3.3V |
| AGND | GND |

> ⚠️ VRU620 与 SIM7600 共用 GPIO14/15, **只能二选一接 UART0**。
> 推荐: SIM7600 走 USB (`/dev/ttyUSB1`), UART0 留给 VRU620。
> VRU620 不支持与 CAN HAT 共用 SPI (SPI 引脚已被占用)。

## 4. 快捷操作 (sysfs GPIO)

```bash
# Pi5 sysfs 编号 = 逻辑号 + 512
# 开机 SIM7600 (GPIO6 拉高 2s)
echo 518 | sudo tee /sys/class/gpio/export
sudo sh -c 'echo out > /sys/class/gpio/gpio518/direction
            echo 1 > /sys/class/gpio/gpio518/value
            sleep 2
            echo 0 > /sys/class/gpio/gpio518/value'

# 检查占用
sudo cat /sys/kernel/debug/gpio | grep -E "GPIO14|GPIO15|GPIO6 |GPIO4 "
```

## 5. CAN 接口启动 (实车 250kbps / 测试 1Mbps)

```bash
# 测试模式 (1Mbps FD)
sudo ip link set can0 up type can bitrate 1000000 dbitrate 8000000 restart-ms 1000 fd on
sudo ip link set can1 up type can bitrate 1000000 dbitrate 8000000 restart-ms 1000 fd on

# 实车模式 (250kbps, MCU/BMS J1939)
sudo ip link set can0 up type can bitrate 250000
sudo ip link set can1 up type can bitrate 250000
```
