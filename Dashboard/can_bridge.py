#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
FS Dashboard — CAN 实时数据桥
=============================
后台线程监听 SocketCAN 通道 (默认 can0, can0), 按 `can_protocol` 解码
车辆 MCU/VCU 报文, 把实时数据写入 `dashboard.DashData`。

- 依赖: python-can (pip3 install python-can)
- 无依赖 / 通道不可用时: 由仪表盘自动回退 DEMO 模式, 不影响运行
- 多电机: `motor=0` 时自动选择"最新活跃"的电机作为当前显示电机
"""

from __future__ import annotations

import threading
import time

from can_protocol import ID_INDEX, decode_frame

try:
    import can as pythoncan
    HAVE_CAN = True
except Exception:  # noqa: BLE001 — 任何导入失败都按未安装处理
    pythoncan = None
    HAVE_CAN = False


class CanBridge:
    """CAN 监听桥: SocketCAN → DashData。

    用法:
        bridge = CanBridge(dash_data, channels=("can0"), motor=0)
        bridge.start()          # 打开总线 + 启动后台线程
        ...
        bridge.stop()
    """

    def __init__(self, dash, channels=("can0"), motor=0, timeout=0.05):
        self.dash = dash
        self.channels = list(channels)
        self.motor = motor          # 0 = 自动选择最新活跃电机, 1~4 = 固定电机
        self.timeout = timeout      # 每通道非阻塞接收超时 (秒)
        self.errors: list[str] = []  # 启动/运行期错误记录
        self.rx_total = 0           # 已解码报文总数
        self.rx_rate = 0.0          # 最近 1 秒解码速率 (帧/秒)
        self.last_frame_t = 0.0     # 最近一帧到达时间 (monotonic)

        self._buses = []
        self._thread: threading.Thread | None = None
        self._stop = threading.Event()
        self._per_motor_t: dict[int, float] = {}   # 电机号 -> 最近帧时间
        self._rate_n = 0
        self._rate_t = time.monotonic()
        self._rx_err_logged = False

    # ── 生命周期 ────────────────────────────────────────────
    def start(self) -> None:
        """打开全部指定通道; 任一通道可用即启动线程, 否则抛 RuntimeError。"""
        if not HAVE_CAN:
            raise RuntimeError("python-can 未安装 (pip3 install python-can)")
        for ch in self.channels:
            try:
                bus = pythoncan.interface.Bus(channel=ch, bustype="socketcan")
            except Exception as e:  # noqa: BLE001
                self.errors.append(f"{ch}: {e}")
                continue
            self._buses.append(bus)
        if not self._buses:
            raise RuntimeError(
                "无法打开任何 CAN 通道: " + "; ".join(self.errors)
                or "无可用通道"
            )
        self._thread = threading.Thread(
            target=self._run, daemon=True, name="can-bridge"
        )
        self._thread.start()

    def stop(self) -> None:
        self._stop.set()
        if self._thread:
            self._thread.join(timeout=2.0)
        for b in self._buses:
            try:
                b.shutdown()
            except Exception:  # noqa: BLE001
                pass
        self._buses.clear()

    def alive(self, window: float = 1.0) -> bool:
        """最近 window 秒内是否收到过帧。"""
        return (time.monotonic() - self.last_frame_t) < window

    # ── 接收循环 ────────────────────────────────────────────
    def _run(self) -> None:
        while not self._stop.is_set():
            for bus in self._buses:
                try:
                    msg = bus.recv(timeout=self.timeout)
                except Exception as e:  # noqa: BLE001 — 接口 down / 断线
                    if not self._rx_err_logged:
                        self.errors.append(f"接收错误: {e}")
                        self._rx_err_logged = True
                    time.sleep(0.5)
                    continue
                if msg is None:
                    continue
                self._on_frame(msg)

    def _on_frame(self, msg) -> None:
        hit = ID_INDEX.get(msg.arbitration_id)
        if hit is None:
            return
        _name, motor = hit
        if self.motor and motor != self.motor:
            return

        now = time.monotonic()
        self._per_motor_t[motor] = now
        self.last_frame_t = now
        self.rx_total += 1

        # 1 秒滑动速率统计
        self._rate_n += 1
        if now - self._rate_t >= 1.0:
            self.rx_rate = self._rate_n / (now - self._rate_t)
            self._rate_n = 0
            self._rate_t = now

        # 自动选择电机: 取最近一帧所属的电机
        if not self.motor:
            self.dash.active_motor = max(
                self._per_motor_t, key=self._per_motor_t.get
            )

        try:
            decoded = decode_frame(msg.arbitration_id, bytes(msg.data))
        except ValueError:
            return
        if decoded is None:
            return
        self._apply(*decoded)

    # ── 数据落盘 ────────────────────────────────────────────
    def _apply(self, name: str, obj) -> None:
        d = self.dash
        if name == "MCU2VCU1":
            d.speed_rpm = obj.speed_rpm
            d.torq = obj.torque_permil
            d.mcu_rdy = obj.mcu_ready
            d.prchg = obj.precharge
            d.hv_ready = obj.mcu_ready and obj.precharge and obj.error_level == 0
            for key, val in obj.faults.items():
                setattr(d, key, val)
        elif name == "MCU2VCU2":
            d.mcu_temp = obj.mcu_temp
            d.mtr_temp = obj.motor_temp
            d.vdc = obj.voltage
            d.idc = obj.dc_current
        # VCU2MCU1 为 VCU→MCU 下行控制报文, 仪表盘只作记录, 不显示
