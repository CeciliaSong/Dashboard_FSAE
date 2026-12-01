# -*- coding: utf-8 -*-
"""
Speeduck 遥测 — CAN 公共部分
============================
- open_can():     用 Python 自带的 SocketCAN 打开 can0（不需要 python-can）
- read_frame():   读一帧，返回 (id, data, is_extended)
- candump_line(): 按 `candump -l` 的格式输出一行，网页回放可以直接导入
- CarDecoder:     把 CAN 报文解码成网页用的字段。规则与网页回放里的解码完全一致
                  （依据 can_protocol.cpp：科列 BMS + MCU2VCU1/2 + 0x200110/0x1000F0）

仪表盘程序照常读 can0，这里另开一个 socket，互不影响。
"""
from __future__ import annotations

import gzip
import socket
import struct

CAN_FRAME = struct.Struct("=IB3x8s")
CAN_EFF_FLAG, CAN_RTR_FLAG, CAN_ERR_FLAG = 0x80000000, 0x40000000, 0x20000000


def open_can(channel: str = "can0") -> socket.socket:
    s = socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
    s.bind((channel,))
    return s


def parse_raw(buf: bytes):
    """把内核的 can_frame 结构拆开；错误帧和远程帧返回 None。"""
    can_id, dlc, data = CAN_FRAME.unpack(buf[:CAN_FRAME.size])
    if can_id & (CAN_ERR_FLAG | CAN_RTR_FLAG):
        return None
    ext = bool(can_id & CAN_EFF_FLAG)
    return (can_id & (0x1FFFFFFF if ext else 0x7FF)), data[:dlc], ext


def candump_line(ts: float, channel: str, can_id: int, data: bytes, ext: bool) -> str:
    return f"({ts:.6f}) {channel} {can_id:08X}#{data.hex().upper()}\n" if ext else \
           f"({ts:.6f}) {channel} {can_id:03X}#{data.hex().upper()}\n"


def iter_candump(path: str):
    """读 candump 日志（可以是 .gz），逐行产出 (ts, id, data, ext)。供回放测试用。"""
    op = gzip.open if path.endswith(".gz") else open
    with op(path, "rt", encoding="utf-8", errors="replace") as f:
        for line in f:
            try:
                ts_s, _ch, frame = line.split()[:3]
                ident, payload = frame.split("#", 1)
                yield float(ts_s.strip("()")), int(ident, 16), bytes.fromhex(payload), len(ident) > 3
            except ValueError:
                continue


# ───────────────────────── 解码 ─────────────────────────
ALARM_BITS = [  # (字节, 位移, 掩码, 名称) — 科列 BMS 0x186540F3
    (0, 6, 3, "单体过压"), (0, 4, 3, "单体欠压"), (0, 2, 3, "单体高温"), (0, 0, 3, "单体低温"),
    (1, 7, 1, "电压采样断线"), (1, 6, 1, "温度采样断线"), (1, 4, 3, "压差过大"), (1, 2, 3, "温差过大"),
    (1, 0, 3, "整组过压"), (2, 6, 3, "整组欠压"), (2, 4, 3, "SOC 过高"), (2, 2, 3, "SOC 过低"),
    (2, 0, 3, "稳态充电过流"), (3, 6, 3, "稳态放电过流"), (3, 4, 3, "瞬态充电过流"), (3, 2, 3, "瞬态放电过流"),
    (3, 0, 3, "BSU 离线"), (4, 7, 1, "均衡故障"), (4, 5, 3, "漏电流超限"), (4, 4, 1, "预充失败"),
    (4, 3, 1, "继电器故障"), (4, 2, 1, "BMU 故障"), (4, 0, 3, "HCU 通信超时"), (5, 7, 1, "高压异常"),
    (5, 6, 1, "霍尔断线"),
]
MCU_FAULTS = [(42, "旋变故障"), (43, "过流"), (44, "过压"), (45, "12V 异常"),
              (46, "欠压"), (47, "功率过载"), (48, "控制器过温"), (49, "电机过温")]
MCU1 = {0x0CFE7CEF: 1, 0x0CB9CCAF: 2, 0x0CFE7BEF: 3, 0x0CFE79EF: 4}
MCU2 = {0x0CFEEEEF: 1, 0x0CB5C2AF: 2, 0x0CFEE2EF: 3, 0x0CFEE0EF: 4}
VCU_COMMAND_M1 = 0x08BC3CA1   # VCU2MCU1（电机 1）：第 2–3 字节为扭矩指令


def _be(d, i): return (d[i] << 8) | d[i + 1]
def _le(d, i): return d[i] | (d[i + 1] << 8)
def _bit(d, p): return (d[p >> 3] >> (p & 7)) & 1


class CarDecoder:
    """累积最新值；snapshot() 给出网页需要的一帧数据。"""

    def __init__(self, kmh_per_rpm: float = 0.012):
        self.kmh_per_rpm = kmh_per_rpm
        self.rpm = self.torq = self.mtr_temp = self.mcu_temp = None
        self.mv = self.mi = self.pv = self.pi = self.soc = self.bms_state = None
        self.alarm, self.alarm_text, self.max_t, self.min_t = 0, "", None, None
        self.pos = self.neg = None
        self.min_v = None                 # 0x186140F3 最低单体电压 mV
        self.request, self.t_request = None, -1e9
        self.cv: dict[int, int] = {}
        self.ct: dict[int, int] = {}
        self.mcu_fault, self.dtc = "", ""
        self.t_bms = self.t_mot = -1e9
        self.has_bms = False
        # 能量积分（从程序启动算起）
        self.kwh = self.km = 0.0
        self.p_int = 0.0
        self.p_sec = 0.0
        self._last_t = None

    def apply(self, t: float, can_id: int, d: bytes) -> bool:
        """吃进一帧；是认识的报文返回 True。"""
        if len(d) < 8 and can_id not in (0x200110, 0x1000F0):
            return False
        if can_id == 0x186040F3:
            self.pv, self.pi = _be(d, 0) * 0.1, _be(d, 2) * 0.1 - 1000
            self.soc, self.bms_state, self.alarm = d[4], d[6] >> 4, d[6] & 15
            self.t_bms, self.has_bms = t, True
        elif can_id == 0x186140F3:
            self.min_v = _be(d, 2)
        elif can_id == 0x186240F3:
            self.max_t, self.min_t = d[0] - 40, d[1] - 40
        elif can_id == 0x186340F3:
            self.pos, self.neg = (d[0] >> 6) & 3, (d[0] >> 4) & 3
        elif can_id == 0x186540F3:
            self.alarm_text = "、".join(n for b, s, m, n in ALARM_BITS if (d[b] >> s) & m)
        elif can_id & 0x1F00FFFF == 0x180050F3:
            pf = (can_id >> 16) & 0xFF
            if pf <= 0x4F:
                for k in range(4):
                    self.cv[pf * 4 + k] = _be(d, k * 2)
            elif 0x50 <= pf <= 0x80:
                for k in range(8):
                    self.ct[(pf - 0x50) * 8 + k] = d[k]
        elif can_id in MCU1:
            self.rpm, self.torq, self.t_mot = _le(d, 0) * 0.5 - 10000, _le(d, 2), t
            self.mcu_fault = "、".join(n for p, n in MCU_FAULTS if _bit(d, p))
        elif can_id in MCU2:
            self.mcu_temp, self.mtr_temp = d[0] - 50, d[1] - 50
            self.mv, self.mi, self.t_mot = _le(d, 2) * 0.1, _le(d, 4) * 0.1 - 1600, t
        elif can_id == VCU_COMMAND_M1:
            self.request, self.t_request = _le(d, 2), t
        elif can_id == 0x200110:
            self.rpm, self.mv, self.mcu_temp, self.t_mot = _le(d, 0), d[2] * 4, d[3] - 40, t
            self.dtc = f"故障码 {d[6]:02X} {d[7]:02X}" if (d[6] or d[7]) else ""
        elif can_id == 0x1000F0:
            self.mtr_temp, self.t_mot = max(d[3], d[4], d[5]) - 40, t
        else:
            return False
        return True

    @staticmethod
    def _array(m: dict[int, int], bad, conv):
        if not m:
            return []
        out = [m.get(i) for i in range(max(m) + 1)]
        while out and (out[-1] is None or bad(out[-1])):
            out.pop()
        return [conv(v) for v in out]

    def snapshot(self, t: float, with_cells: bool = True) -> dict:
        alive = (t - self.t_bms < 1.5) if self.has_bms else (t - self.t_mot < 1.5)
        pv = self.pv if self.has_bms else self.mv
        pi = self.pi if self.has_bms else self.mi
        if self._last_t is not None:
            dt = t - self._last_t
            if 0 < dt < 3 and alive:
                kw = (pv or 0) * (pi or 0) / 1000
                self.kwh += kw * dt / 3600
                self.km += abs(self.rpm or 0) * self.kmh_per_rpm * dt / 3600
                self.p_int += kw * dt
                self.p_sec += dt
        self._last_t = t
        cv = self._array(self.cv, lambda v: v == 0 or v >= 0xFFF0, lambda v: round((v or 0) / 1000, 3))
        ct = self._array(self.ct, lambda v: v == 0 or v >= 0xF0, lambda v: (v if v is not None else 40) - 40)
        snap = {
            "data_alive": alive, "host_ts": round(t * 1000),
            "speed_rpm": self.rpm, "speed_kmh": None if self.rpm is None else round(abs(self.rpm) * self.kmh_per_rpm, 2),
            "torq": self.torq,
            "torque_request_permil": self.request if (t - self.t_request < 1.5 and self.request is not None and self.request <= 1000) else None,
            "cell_v_min": self.min_v,
            "pack_voltage": None if pv is None else round(pv, 1), "pack_current": None if pi is None else round(pi, 1),
            "average_battery_kw": round(self.p_int / self.p_sec, 2) if self.p_sec else None, "power_sample_seconds": round(self.p_sec),
            "energy_kwh": round(self.kwh, 4), "distance_km": round(self.km, 4),
            "soc": self.soc, "mtr_temp": self.mtr_temp, "mcu_temp": self.mcu_temp,
            "bms_max_temp": self.max_t if self.max_t is not None else (max(ct) if ct else None),
            "bms_min_temp": self.min_t if self.min_t is not None else (min(ct) if ct else None),
            "hv_ready": (self.bms_state == 5) if self.has_bms else None, "bms_state": self.bms_state,
            "alarm_level": 0, "bms_alarm_level": self.alarm, "alarm_text": self.alarm_text if self.alarm else "",
            "mcu_fault_text": "、".join(x for x in (self.mcu_fault, self.dtc) if x),
            "bms_pos_rly": True if self.pos is None else self.pos == 1,
            "bms_neg_rly": True if self.neg is None else self.neg == 1,
            "has_bms": self.has_bms,
        }
        if with_cells:
            snap["cell_v"], snap["cell_t"] = cv, ct
        return snap
