#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
FS Dashboard — CAN 报文模拟器 (DBC 编码)
=======================================
按真实 DBC 定义编码并周期发送 MCU2VCU1 / MCU2VCU2 报文,
用于在没有整车 / 测试台时验证"仪表盘解析链路"是否正常。

典型用法 (can0 → can0 物理回环, 与 canfd_waveshare_test.sh 接线一致):

    终端1:  python3 can_sim.py --channel can0 --motor 1
    终端2:  python3 dashboard.py --can --channel can0

可选: --faults 周期性注入故障位, 验证故障报警显示。
"""

from __future__ import annotations
raise SystemExit(123)

import argparse
import math
import sys
import time

from can_protocol import (
    McuAnalog,
    McuStatus,
    encode_mcu2vcu1,
    encode_mcu2vcu2,
    MCU2VCU1_IDS,
    MCU2VCU2_IDS,
)

try:
    import can
except ImportError:
    print("缺少 python-can: pip3 install python-can")
    raise SystemExit(1)


def build_frame(t: float, motor: int, inject_faults: bool):
    """生成一帧物理值 (含行驶循环), 返回 (McuStatus, McuAnalog)。"""
    # ── 行驶循环: 0~8s 从 0 加速到 9000rpm, 之后巡航波动 ──
    if t < 8.0:
        rpm = 9000.0 * (t / 8.0)
    else:
        rpm = 7500.0 + 1500.0 * math.sin(t * 0.15)

    torque = 700 - 350 * math.exp(-t * 0.3) + 150 * math.sin(t * 0.13)
    torque = max(0, min(1000, torque))

    ready = t > 0.5
    precharge = t > 1.2
    selfcheck = t > 0.3
    error_level = 0

    faults = {}
    if inject_faults:
        # 每 10s 注入一次持续 1.5s 的过流/欠压故障
        phase = t % 10.0
        if 6.0 < phase < 7.5:
            faults["foc"] = True
            error_level = max(error_level, 1)
        if 8.0 < phase < 9.0:
            faults["fuv"] = True
            error_level = max(error_level, 2)

    s = McuStatus(
        motor=motor,
        speed_rpm=rpm,
        torque_permil=int(torque),
        mode=1,
        mcu_ready=ready,
        precharge=precharge,
        selfcheck=selfcheck,
        error_level=error_level,
        faults=faults,
    )

    # ── 模拟量: 温度缓慢爬升, 电压随扭矩跌落 ──
    a = McuAnalog(
        motor=motor,
        mcu_temp=min(120, 45 + t * 0.05 + 8 * math.sin(t * 0.05)),
        motor_temp=min(120, 35 + t * 0.06 + 6 * math.sin(t * 0.04)),
        voltage=355.0 - (torque / 1000.0) * 25 + 5 * math.sin(t * 0.09),
        dc_current=torque * 0.12 + 10 * math.sin(t * 0.3),
        ac_current=torque * 0.11 + 8 * math.sin(t * 0.3),
    )
    return s, a


def main() -> None:
    ap = argparse.ArgumentParser(
        description="FS Dashboard CAN 模拟器 (按真实 DBC 编码发包)",
        formatter_class=argparse.ArgumentDefaultsHelpFormatter,
    )
    ap.add_argument("--channel", default="can0", help="发送通道")
    ap.add_argument("--motor", type=int, default=1, choices=[1, 2, 3, 4],
                    help="模拟电机号")
    ap.add_argument("--rate", type=float, default=20.0, help="发送频率 (Hz)")
    ap.add_argument("--faults", action="store_true",
                    help="周期性注入故障位 (验证报警显示)")
    args = ap.parse_args()

    bus = can.interface.Bus(channel=args.channel, bustype="socketcan")
    dt = 1.0 / args.rate
    t0 = time.monotonic()
    next_t = t0
    n = 0

    print(f"[SIM] 通道={args.channel} 电机=M{args.motor} 频率={args.rate:.0f}Hz"
          f" 故障注入={'开' if args.faults else '关'}")
    print(f"[SIM] Ctrl+C 退出")
    try:
        while True:
            t = time.monotonic() - t0
            s, a = build_frame(t, args.motor, args.faults)

            # 扩展 ID 必须显式标记, 否则 0x8C... 会被截断
            bus.send(can.Message(
                arbitration_id=MCU2VCU1_IDS[args.motor],
                data=encode_mcu2vcu1(s),
                is_extended_id=True,
            ))
            bus.send(can.Message(
                arbitration_id=MCU2VCU2_IDS[args.motor],
                data=encode_mcu2vcu2(a),
                is_extended_id=True,
            ))
            n += 2

            if n % (args.rate * 2) == 0:
                sys.stdout.write(
                    f"\r[SIM] rpm={s.speed_rpm:7.0f} "
                    f"torq={s.torque_permil:4d}‰ "
                    f"V={a.voltage:6.1f}V I={a.dc_current:6.1f}A "
                    f"T_mcu={a.mcu_temp:5.1f}°C T_mot={a.motor_temp:5.1f}°C "
                    f"faults={[k for k, v in s.faults.items() if v] or '-'}   "
                )
                sys.stdout.flush()

            next_t += dt
            time.sleep(max(0.0, next_t - time.monotonic()))
    except KeyboardInterrupt:
        print("\n[SIM] 已停止")


if __name__ == "__main__":
    main()
