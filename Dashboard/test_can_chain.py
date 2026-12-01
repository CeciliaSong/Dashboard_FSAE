#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
FS Dashboard — CAN 解析链路集成测试 (无需硬件)
=============================================
覆盖: DBC 编解码 → CanBridge 分发 → DashData 落盘 → 自动电机选择。

运行: python3 test_can_chain.py
"""

import sys
import types

sys.path.insert(0, __file__.rsplit("/", 1)[0])

from can_bridge import CanBridge          # noqa: E402
from can_protocol import (                # noqa: E402
    McuAnalog, McuStatus,
    encode_mcu2vcu1, encode_mcu2vcu2,
    MCU2VCU1_IDS, MCU2VCU2_IDS,
)
from dashboard import DashData            # noqa: E402

FAILS = 0


def check(label, got, want):
    global FAILS
    ok = abs(got - want) < 1e-6 if isinstance(want, float) else got == want
    print(f"  {'✓' if ok else '✗'} {label}: {got!r}" + ("" if ok else f" (期望 {want!r})"))
    if not ok:
        FAILS += 1


def msg(aid, data):
    return types.SimpleNamespace(arbitration_id=aid, data=data, dlc=len(data))


def main() -> None:
    d = DashData()
    b = CanBridge(d, channels=("can0",))   # 不 start, 直接喂帧

    # ── 电机 1: 1000rpm / 600‰ / 过流故障 / 50°C / 355V / 12.3A ──
    s1 = McuStatus(motor=1, speed_rpm=1000.0, torque_permil=600, mode=1,
                   mcu_ready=True, precharge=True, selfcheck=True,
                   error_level=0, faults={"foc": True})
    a1 = McuAnalog(motor=1, mcu_temp=50.0, motor_temp=40.0, voltage=355.0,
                   dc_current=12.3, ac_current=5.0)
    b._on_frame(msg(MCU2VCU1_IDS[1], encode_mcu2vcu1(s1)))
    b._on_frame(msg(MCU2VCU2_IDS[1], encode_mcu2vcu2(a1)))

    # ── 电机 2 随后到达 → 自动切换 ──
    s2 = McuStatus(motor=2, speed_rpm=2000.0, torque_permil=300, mode=1,
                   mcu_ready=True, precharge=False, selfcheck=True,
                   error_level=0, faults={})
    b._on_frame(msg(MCU2VCU1_IDS[2], encode_mcu2vcu1(s2)))

    check("active_motor 自动切到 M2", d.active_motor, 2)
    d.update()                      # 仪表盘每帧都会调用, 计算 speed_kmh
    check("speed_rpm", d.speed_rpm, 2000.0)
    check("speed_kmh (×0.012)", d.speed_kmh, 24.0)
    check("torq", d.torq, 300)
    check("foc 已清除 (M2 无故障)", d.foc, False)
    check("hv_ready (precharge=False)", d.hv_ready, False)

    # ── 切回电机 1 → 故障/温度/电压恢复 ──
    b._on_frame(msg(MCU2VCU1_IDS[1], encode_mcu2vcu1(s1)))
    b._on_frame(msg(MCU2VCU2_IDS[1], encode_mcu2vcu2(a1)))
    check("active_motor 切回 M1", d.active_motor, 1)
    check("foc 恢复", d.foc, True)
    check("mtr_temp", d.mtr_temp, 40.0)
    check("mcu_temp", d.mcu_temp, 50.0)
    check("vdc", d.vdc, 355.0)
    check("idc", d.idc, 12.3)
    check("hv_ready (全部正常)", d.hv_ready, True)
    check("rx_total", b.rx_total, 5)   # 共喂入 5 帧 (2+1+2)
    check("alive()", b.alive(), True)

    # ── 固定电机模式: motor=2 时忽略 M1 帧 ──
    b2 = CanBridge(d, channels=("can0",), motor=2)
    b2._on_frame(msg(MCU2VCU1_IDS[1], encode_mcu2vcu1(s1)))
    check("固定 M2 时忽略 M1 帧", b2.rx_total, 0)

    print(f"\n{'全部通过 ✅' if FAILS == 0 else f'{FAILS} 项失败 ❌'}")
    raise SystemExit(0 if FAILS == 0 else 1)


if __name__ == "__main__":
    main()
