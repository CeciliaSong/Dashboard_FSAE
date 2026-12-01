#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
FS Dashboard — MH1000 MCU / RapidECU_U3 VCU CAN 报文解析模块
============================================================

依据 `ECU_MCU_SUMMARY.md` 中归纳的 DBC 定义 (H38 四组 DBC) 实现:

  报文名      方向        CAN ID (电机1)    内容
  ──────────  ─────────  ────────────────  ──────────────────────────────────
  MCU2VCU1    MCU → VCU  0x8CFE7CEF        转速/扭矩/模式/就绪/预充/自检/9种故障
  MCU2VCU2    MCU → VCU  0x8CFEEEEF        控制器温度/电机温度/母线电压/直流/交流电流
  VCU2MCU1    VCU → MCU  0x88BC3CA1        转速限制/扭矩指令/控制模式/档位

- 四组电机各有一套 ID (电机1~4), 仪表盘默认自动选择最新活跃的电机。
- 所有报文均为 8 字节标准 CAN 帧 (非 FD), 29 位扩展 ID, Intel(小端) 位布局。
- 本模块为纯 Python, 无任何硬件/第三方依赖, 可直接自测:

      python3 can_protocol.py

编码函数 (encode_*) 供 `can_sim.py` 模拟器使用, 与解码严格互逆,
保证模拟器发出的报文与真实 MCU 字节级一致。
"""

from __future__ import annotations

from dataclasses import dataclass, field

# ──────────────────────────────────────────────────────────────
# 1. CAN ID 映射 (DBC 定义, 4 组电机)
#
# ⚠️ 实测修正 (2026-08-04, can0→can0 回环):
#    文档/DBC 中的 0x8CFE7CEF 等 ID 超出 29 位扩展帧上限 0x1FFFFFFF
#    (32 位打包表示, 高位为扩展帧标志)。CAN 控制器发送/接收时会截断
#    为低 29 位, 故线上真实 ID 为 0x0CFE7CEF 等。此处直接使用真实 ID。
# ──────────────────────────────────────────────────────────────
MCU2VCU1_IDS = {1: 0x0CFE7CEF, 2: 0x0CB9CCAF, 3: 0x0CFE7BEF, 4: 0x0CFE79EF}
MCU2VCU2_IDS = {1: 0x0CFEEEEF, 2: 0x0CB5C2AF, 3: 0x0CFEE2EF, 4: 0x0CFEE0EF}
VCU2MCU1_IDS = {1: 0x08BC3CA1, 2: 0x08B46721, 3: 0x08BC4CA1, 4: 0x08BC7CA1}

# arbitration_id -> (报文名, 电机号)  反查索引
ID_INDEX: dict[int, tuple[str, int]] = {}
for _name, _map in (("MCU2VCU1", MCU2VCU1_IDS),
                    ("MCU2VCU2", MCU2VCU2_IDS),
                    ("VCU2MCU1", VCU2MCU1_IDS)):
    for _motor, _aid in _map.items():
        ID_INDEX[_aid] = (_name, _motor)

# 故障位定义: (仪表盘字段名, DBC 信号名, 起始位)
FAULT_BITS: list[tuple[str, str, int]] = [
    ("frs", "Resolve_Error",     42),   # 旋变故障
    ("foc", "OverCurrent_error", 43),   # 过流
    ("fov", "OverVoltage_error", 44),   # 过压
    ("f12", "12V_error",         45),   # 12V/24V 异常
    ("fuv", "LowVoltage_error",  46),   # 欠压
    ("fop", "OverPower_error",   47),   # 功率过载
    ("fmt", "MCU_Temp_error",    48),   # 控制器过温
    ("fit", "MotorTemp_error",   49),   # 电机过温
]

GEAR_NAMES = {0: "N", 1: "D", 2: "R", 3: "?"}

# ──────────────────────────────────────────────────────────────
# 2. 位域读写工具 (Intel 小端布局: 起始位为字节内最低位)
# ──────────────────────────────────────────────────────────────
def _bit(data: bytes, pos: int) -> int:
    return (data[pos >> 3] >> (pos & 7)) & 1

def _set_bit(buf: bytearray, pos: int, val: bool) -> None:
    if val:
        buf[pos >> 3] |= 1 << (pos & 7)
    else:
        buf[pos >> 3] &= ~(1 << (pos & 7))

def _u8(data: bytes, pos: int) -> int:
    return data[pos >> 3]

def _set_u8(buf: bytearray, pos: int, val: int) -> None:
    buf[pos >> 3] = val & 0xFF

def _u16le(data: bytes, pos: int) -> int:
    b = pos >> 3
    return data[b] | (data[b + 1] << 8)

def _set_u16le(buf: bytearray, pos: int, val: int) -> None:
    b = pos >> 3
    buf[b] = val & 0xFF
    buf[b + 1] = (val >> 8) & 0xFF

# ──────────────────────────────────────────────────────────────
# 3. 解码结果结构体
# ──────────────────────────────────────────────────────────────
@dataclass
class McuStatus:
    """MCU2VCU1 — MCU 状态与故障反馈 (MCU → VCU)"""
    motor: int = 1
    speed_rpm: float = 0.0        # Speed_Feedback  ×0.5, -10000  (-10000~10000 rpm)
    torque_permil: int = 0        # Torque_Feedback ×1, 0         (0~1000 ‰)
    mode: int = 0                 # Mode_Feedback   ×1, 0
    mcu_ready: bool = False       # MCU_Ready
    precharge: bool = False       # PrechargeState
    selfcheck: bool = False       # Selfcheck
    error_level: int = 0          # Error_All       ×1, 0  (0~3 综合报警等级)
    faults: dict = field(default_factory=dict)   # 字段名 -> bool (见 FAULT_BITS)

@dataclass
class McuAnalog:
    """MCU2VCU2 — MCU 模拟量反馈 (MCU → VCU)"""
    motor: int = 1
    mcu_temp: float = 0.0         # MCU_Temp            ×1,  -50  (-50~200 °C)
    motor_temp: float = 0.0       # Motor_Temp          ×1,  -50  (-50~200 °C)
    voltage: float = 0.0          # Voltage_Feedback    ×0.1, 0   (0~1000 V)
    dc_current: float = 0.0       # DC_Current_feedback ×0.1, -1600
    ac_current: float = 0.0       # AC_Current_Feedback ×0.1, -1600

@dataclass
class VcuCmd:
    """VCU2MCU1 — VCU 控制指令 (VCU → MCU, 仪表盘只记录不显示)"""
    motor: int = 1
    speed_limit: float = 0.0      # Speed_Limit   ×0.5, -10000
    torque_cmd: int = 0           # Torque_Control ×1, 0
    control_mode: int = 0         # Control_mode  ×1, 0
    gear: int = 0                 # Gear          ×1, 0  (0=N 1=D 2=R)

    @property
    def gear_name(self) -> str:
        return GEAR_NAMES.get(self.gear, "?")

# ──────────────────────────────────────────────────────────────
# 4. 解码
# ──────────────────────────────────────────────────────────────
def decode_mcu2vcu1(data: bytes, motor: int = 1) -> McuStatus:
    """解析 MCU2VCU1 (8 字节)。"""
    if len(data) < 8:
        raise ValueError(f"MCU2VCU1 需要 8 字节, 实际 {len(data)}")
    s = McuStatus(motor=motor)
    s.speed_rpm = _u16le(data, 0) * 0.5 - 10000.0
    s.torque_permil = _u16le(data, 16)
    s.mode = _u8(data, 32)
    s.mcu_ready = bool(_bit(data, 40))
    s.precharge = bool(_bit(data, 41))
    s.selfcheck = bool(_bit(data, 55))
    s.error_level = _u8(data, 56) & 0x03
    for key, _name, pos in FAULT_BITS:
        s.faults[key] = bool(_bit(data, pos))
    return s

def decode_mcu2vcu2(data: bytes, motor: int = 1) -> McuAnalog:
    """解析 MCU2VCU2 (8 字节)。"""
    if len(data) < 8:
        raise ValueError(f"MCU2VCU2 需要 8 字节, 实际 {len(data)}")
    a = McuAnalog(motor=motor)
    a.mcu_temp = _u8(data, 0) - 50.0
    a.motor_temp = _u8(data, 8) - 50.0
    a.voltage = _u16le(data, 16) * 0.1
    a.dc_current = _u16le(data, 32) * 0.1 - 1600.0
    a.ac_current = _u16le(data, 48) * 0.1 - 1600.0
    return a

def decode_vcu2mcu1(data: bytes, motor: int = 1) -> VcuCmd:
    """解析 VCU2MCU1 (8 字节)。"""
    if len(data) < 8:
        raise ValueError(f"VCU2MCU1 需要 8 字节, 实际 {len(data)}")
    c = VcuCmd(motor=motor)
    c.speed_limit = _u16le(data, 0) * 0.5 - 10000.0
    c.torque_cmd = _u16le(data, 16)
    c.control_mode = _u8(data, 32)
    c.gear = _u8(data, 40) & 0x03
    return c

def decode_frame(arb_id: int, data: bytes):
    """按 CAN ID 分发解码。

    返回 (报文名, 解码对象) 或 None (未知 ID)。
    已知 ID 但长度不足时抛 ValueError。
    """
    hit = ID_INDEX.get(arb_id)
    if hit is None:
        return None
    name, motor = hit
    if name == "MCU2VCU1":
        return name, decode_mcu2vcu1(data, motor)
    if name == "MCU2VCU2":
        return name, decode_mcu2vcu2(data, motor)
    return name, decode_vcu2mcu1(data, motor)

# ──────────────────────────────────────────────────────────────
# 5. 编码 (与解码互逆, 供模拟器 / 回环测试使用)
# ──────────────────────────────────────────────────────────────
def encode_mcu2vcu1(s: McuStatus) -> bytes:
    b = bytearray(8)
    _set_u16le(b, 0, int(round((s.speed_rpm + 10000.0) / 0.5)))
    _set_u16le(b, 16, max(0, min(65535, int(s.torque_permil))))
    _set_u8(b, 32, s.mode & 0xFF)
    _set_bit(b, 40, s.mcu_ready)
    _set_bit(b, 41, s.precharge)
    _set_bit(b, 55, s.selfcheck)
    _set_u8(b, 56, s.error_level & 0x03)
    for key, _name, pos in FAULT_BITS:
        _set_bit(b, pos, s.faults.get(key, False))
    return bytes(b)

def encode_mcu2vcu2(a: McuAnalog) -> bytes:
    b = bytearray(8)
    _set_u8(b, 0, int(round(a.mcu_temp + 50.0)))
    _set_u8(b, 8, int(round(a.motor_temp + 50.0)))
    _set_u16le(b, 16, int(round(a.voltage / 0.1)))
    _set_u16le(b, 32, int(round((a.dc_current + 1600.0) / 0.1)))
    _set_u16le(b, 48, int(round((a.ac_current + 1600.0) / 0.1)))
    return bytes(b)

def encode_vcu2mcu1(c: VcuCmd) -> bytes:
    b = bytearray(8)
    _set_u16le(b, 0, int(round((c.speed_limit + 10000.0) / 0.5)))
    _set_u16le(b, 16, max(0, min(65535, int(c.torque_cmd))))
    _set_u8(b, 32, c.control_mode & 0xFF)
    _set_u8(b, 40, c.gear & 0x03)
    return bytes(b)

# ──────────────────────────────────────────────────────────────
# 6. 自测: 已知字节向量 + 编码解码往返
# ──────────────────────────────────────────────────────────────
def _self_test() -> int:
    fails = 0

    def check(label: str, got, want):
        nonlocal fails
        if isinstance(want, float):
            ok = abs(got - want) < 1e-6
        else:
            ok = got == want
        if not ok:
            fails += 1
            print(f"  ✗ {label}: 期望 {want!r}, 实际 {got!r}")
        else:
            print(f"  ✓ {label}")

    # --- 向量 1: MCU2VCU1 ---
    # speed=1000rpm -> raw=(1000+10000)/0.5=22000=0x55F0 -> [F0,55]
    # torque=600‰  -> raw=600=0x258 -> [58,02]; mode=2 -> [02]
    # MCU_Ready=1(bit40), OverCurrent=1(bit43), Error_All=1(bit56)
    v1 = bytes([0xF0, 0x55, 0x58, 0x02, 0x02, 0x09, 0x00, 0x01])
    s = decode_mcu2vcu1(v1, 1)
    check("V1 speed_rpm", s.speed_rpm, 1000.0)
    check("V1 torque", s.torque_permil, 600)
    check("V1 mode", s.mode, 2)
    check("V1 mcu_ready", s.mcu_ready, True)
    check("V1 precharge", s.precharge, False)
    check("V1 foc", s.faults.get("foc"), True)
    check("V1 fov", s.faults.get("fov"), False)
    check("V1 error_level", s.error_level, 1)
    check("V1 encode 互逆", encode_mcu2vcu1(s), v1)

    # --- 向量 2: MCU2VCU2 ---
    # mcu_temp=50 -> raw=100=0x64; motor_temp=40 -> raw=90=0x5A
    # voltage=355.0 -> raw=3550=0x0DDE -> [DE,0D]
    # dc=12.3A -> raw=(12.3+1600)/0.1=16123=0x3EFB -> [FB,3E]
    # ac=5.0A  -> raw=(5.0+1600)/0.1=16050=0x3EB2 -> [B2,3E]
    v2 = bytes([0x64, 0x5A, 0xDE, 0x0D, 0xFB, 0x3E, 0xB2, 0x3E])
    a = decode_mcu2vcu2(v2, 1)
    check("V2 mcu_temp", a.mcu_temp, 50.0)
    check("V2 motor_temp", a.motor_temp, 40.0)
    check("V2 voltage", a.voltage, 355.0)
    check("V2 dc_current", a.dc_current, 12.3)
    check("V2 ac_current", a.ac_current, 5.0)
    check("V2 encode 互逆", encode_mcu2vcu2(a), v2)

    # --- 向量 3: VCU2MCU1 ---
    # speed_limit=6000 -> raw=(6000+10000)/0.5=32000=0x7D00 -> [00,7D]
    # torque_cmd=500 -> [F4,01]; mode=1; gear=1(D)
    v3 = bytes([0x00, 0x7D, 0xF4, 0x01, 0x01, 0x01, 0x00, 0x00])
    c = decode_vcu2mcu1(v3, 1)
    check("V3 speed_limit", c.speed_limit, 6000.0)
    check("V3 torque_cmd", c.torque_cmd, 500)
    check("V3 control_mode", c.control_mode, 1)
    check("V3 gear", c.gear, 1)
    check("V3 gear_name", c.gear_name, "D")
    check("V3 encode 互逆", encode_vcu2mcu1(c), v3)

    # --- 分发: 四组电机 ID ---
    for m, aid in ((1, 0x0CFE7CEF), (2, 0x0CB9CCAF), (3, 0x0CFE7BEF), (4, 0x0CFE79EF)):
        name, obj = decode_frame(aid, v1)
        check(f"dispatch M{m} {hex(aid)}", (name, obj.motor), ("MCU2VCU1", m))
    check("未知 ID", decode_frame(0x123, v1), None)

    return fails

def _print_id_table() -> None:
    print("CAN ID 速查表 (扩展帧, 8 字节):")
    print(f"  {'报文':<10} {'M1':<12} {'M2':<12} {'M3':<12} {'M4':<12}")
    for name, m in (("MCU2VCU1", MCU2VCU1_IDS), ("MCU2VCU2", MCU2VCU2_IDS),
                    ("VCU2MCU1", VCU2MCU1_IDS)):
        row = "  ".join(f"0x{m[i]:08X}" for i in (1, 2, 3, 4))
        print(f"  {name:<10} {row}")

if __name__ == "__main__":
    _print_id_table()
    print("\n自测:")
    n = _self_test()
    print(f"\n{'全部通过 ✅' if n == 0 else f'{n} 项失败 ❌'}")
    raise SystemExit(0 if n == 0 else 1)
