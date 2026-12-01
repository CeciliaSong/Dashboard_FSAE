// FS Dashboard — can_protocol 实现 (Intel 小端位操作 + 自测)
#include "can_protocol.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace fsc {

// ─────────────── 位域读写 (起始位 = 字节内最低位) ───────────────
static inline bool bit(const uint8_t *d, int pos) {
    return (d[pos >> 3] >> (pos & 7)) & 1;
}
static inline void setBit(uint8_t *b, int pos, bool v) {
    if (v) b[pos >> 3] |= (uint8_t)(1u << (pos & 7));
    else   b[pos >> 3] &= (uint8_t)~(1u << (pos & 7));
}
static inline uint8_t u8(const uint8_t *d, int pos) { return d[pos >> 3]; }
static inline void setU8(uint8_t *b, int pos, uint8_t v) { b[pos >> 3] = v; }
static inline uint16_t u16le(const uint8_t *d, int pos) {
    return (uint16_t)(d[pos >> 3] | (d[(pos >> 3) + 1] << 8));
}
static inline void setU16le(uint8_t *b, int pos, uint16_t v) {
    b[pos >> 3] = (uint8_t)(v & 0xFF);
    b[(pos >> 3) + 1] = (uint8_t)(v >> 8);
}

// ─────────────── ID 映射 ──────────────────────────────────────
bool lookupId(uint32_t id, const char **name, int *motor) {
    for (int m = 0; m < 4; ++m) {
        if (id == MCU2VCU1_IDS[m]) { *name = "MCU2VCU1"; *motor = m + 1; return true; }
        if (id == MCU2VCU2_IDS[m]) { *name = "MCU2VCU2"; *motor = m + 1; return true; }
        if (id == VCU2MCU1_IDS[m]) { *name = "VCU2MCU1"; *motor = m + 1; return true; }
    }
    if (id == BMS2VCU_ID)  { *name = "BMS2VCU";  *motor = 0; return true; }
    if (id == VCU2DASH_ID) { *name = "VCU2DASH"; *motor = 0; return true; }
    // 科列 BMS 真实报文 (motor=0, 由 lookupBmsId 细分)
    int frame = 0;
    if (lookupBmsId(id, name, &frame)) { *motor = 0; return true; }
    return false;
}

// ─────────────── 科列 BMS 报文识别 ────────────────────────────
bool lookupBmsId(uint32_t id, const char **name, int *frame) {
    *frame = 0;
    if (id == BMS_INFO_ID)  { *name = "BMS_INFO";  return true; }
    if (id == BMS_MAXV_ID)  { *name = "BMS_MAXV";  return true; }
    if (id == BMS_MAXT_ID)  { *name = "BMS_MAXT";  return true; }
    if (id == BMS_RELAY_ID) { *name = "BMS_RELAY"; return true; }
    if (id == BMS_POWER_ID) { *name = "BMS_POWER"; return true; }
    if (id == BMS_ALARM_ID) { *name = "BMS_ALARM"; return true; }
    // 单体电压: 0x180050F3 + frame<<16, frame=PF=0x00~0x4F (PS/SA 固定 0x50F3)
    // 掩码 0x1F00FFFF: 保留 PRIO/R/DP + PS + SA, 掩掉 PF (帧号位)
    if ((id & 0x1F00FFFF) == (BMS_CELLV_BASE & 0x1F00FFFF)) {
        int f = (int)((id >> 16) & 0xFF);
        if (f <= 0x4F) { *name = "BMS_CELLV"; *frame = f; return true; }
    }
    // 单体温度: 0x185050F3 + frame<<16, frame=PF-0x50=0x00~0x30 (PF 0x50~0x80)
    if ((id & 0x1F00FFFF) == (BMS_CELLT_BASE & 0x1F00FFFF)) {
        int f = (int)((id >> 16) & 0xFF) - 0x50;
        if (f >= 0 && f <= 0x30) { *name = "BMS_CELLT"; *frame = f; return true; }
    }
    return false;
}

// ─────────────── 解码 ─────────────────────────────────────────
McuStatus decode_mcu2vcu1(const uint8_t data[8], int motor) {
    McuStatus s;
    s.motor = motor;
    s.speed_rpm    = (float)((int)u16le(data, 0) * 0.5 - 10000.0);
    s.torque_permil = (int)u16le(data, 16);
    s.mode          = u8(data, 32);
    s.mcu_ready     = bit(data, 40);
    s.precharge     = bit(data, 41);
    s.selfcheck     = bit(data, 55);
    s.error_level   = u8(data, 56) & 0x03;
    for (int i = 0; i < FAULT_COUNT; ++i)
        s.faults[i] = bit(data, FAULT_BITS[i]);
    return s;
}

McuAnalog decode_mcu2vcu2(const uint8_t data[8], int motor) {
    McuAnalog a;
    a.motor      = motor;
    a.mcu_temp   = (float)(u8(data, 0) - 50);
    a.motor_temp = (float)(u8(data, 8) - 50);
    a.voltage    = (float)(u16le(data, 16) * 0.1);
    a.dc_current = (float)(u16le(data, 32) * 0.1 - 1600.0);
    a.ac_current = (float)(u16le(data, 48) * 0.1 - 1600.0);
    return a;
}

VcuCmd decode_vcu2mcu1(const uint8_t data[8], int motor) {
    VcuCmd c;
    c.motor        = motor;
    c.speed_limit  = (float)((int)u16le(data, 0) * 0.5 - 10000.0);
    c.torque_cmd   = (int)u16le(data, 16);
    c.control_mode = u8(data, 32);
    c.gear         = u8(data, 40) & 0x03;
    return c;
}

const char *VcuCmd::gearName() const {
    static const char *g[] = {"N", "D", "R", "?"};
    return g[(gear >= 0 && gear <= 3) ? gear : 3];
}

BmsStatus decode_bms2vcu(const uint8_t data[8]) {
    BmsStatus b;
    b.soc          = u8(data, 0);
    b.soh          = u8(data, 8);
    b.pack_voltage = (float)(u16le(data, 16) * 0.1);
    b.pack_current = (float)(u16le(data, 32) * 0.1 - 1600.0);
    b.max_temp     = (float)(u8(data, 48) - 50);
    b.faults       = u8(data, 56);
    return b;
}

VcuDash decode_vcudash(const uint8_t data[8]) {
    VcuDash d;
    d.bspd           = bit(data, 0);
    d.brake_active   = bit(data, 1);
    d.brake_pressure = (float)(u16le(data, 8) * 0.1);
    d.sector1        = (float)(u16le(data, 24) * 0.001);
    d.sector2        = (float)(u16le(data, 40) * 0.001);
    return d;
}

bool decode_frame(uint32_t id, const uint8_t data[8],
                  const char **name, McuStatus *s, McuAnalog *a,
                  VcuCmd *c, BmsStatus *b, VcuDash *d) {
    int motor;
    if (!lookupId(id, name, &motor)) return false;
    if (std::strcmp(*name, "MCU2VCU1") == 0)      { *s = decode_mcu2vcu1(data, motor); }
    else if (std::strcmp(*name, "MCU2VCU2") == 0) { *a = decode_mcu2vcu2(data, motor); }
    else if (std::strcmp(*name, "VCU2MCU1") == 0) { *c = decode_vcu2mcu1(data, motor); }
    else if (std::strcmp(*name, "BMS2VCU") == 0)  { *b = decode_bms2vcu(data); }
    else if (std::strcmp(*name, "VCU2DASH") == 0) { *d = decode_vcudash(data); }
    return true;
}

// ─────────────── 科列 BMS 解码 (Motorola 大端) ──────────────────
static inline uint16_t u16be(const uint8_t *d, int byte) {
    return (uint16_t)((d[byte] << 8) | d[byte + 1]);
}

BmsInfo decode_bms_info(const uint8_t data[8]) {
    BmsInfo b;
    b.voltage     = (float)(u16be(data, 0) * 0.1);
    b.current     = (float)(u16be(data, 2) * 0.1 - 1000.0);
    b.soc         = data[4];
    b.soh         = data[5];
    b.state       = data[6] >> 4;
    b.alarm_level = data[6] & 0x0F;
    b.life        = data[7];
    return b;
}

BmsMaxV decode_bms_maxv(const uint8_t data[8]) {
    BmsMaxV b;
    b.max_cell_mv = u16be(data, 0);
    b.min_cell_mv = u16be(data, 2);
    b.max_cell_no = data[4];
    b.min_cell_no = data[5];
    return b;
}

BmsMaxT decode_bms_maxt(const uint8_t data[8]) {
    BmsMaxT b;
    b.max_temp    = data[0] - 40;
    b.min_temp    = data[1] - 40;
    b.max_temp_no = data[2];
    b.min_temp_no = data[3];
    b.cooling     = (data[4] & 0x01) != 0;
    b.heating     = (data[5] & 0x01) != 0;
    return b;
}

BmsRelay decode_bms_relay(const uint8_t data[8]) {
    BmsRelay b;
    b.pos          = (data[0] >> 6) & 0x03;
    b.neg          = (data[0] >> 4) & 0x03;
    b.pre          = (data[0] >> 2) & 0x03;
    b.on_chr       = data[0] & 0x03;
    b.off_chr      = (data[1] >> 6) & 0x03;
    b.chr_state    = (data[2] >> 4) & 0x0F;
    b.chr_comm     = ((data[2] >> 3) & 0x01) != 0;
    b.chr_offcc2   = ((data[2] >> 2) & 0x01) != 0;
    b.chr_oncc     = data[2] & 0x03;
    b.chr_req_volt = (float)(u16be(data, 4) * 0.1);
    b.chr_req_curr = (float)(u16be(data, 6) * 0.1);
    return b;
}

BmsPower decode_bms_power(const uint8_t data[8]) {
    BmsPower b;
    b.max_chr_curt = u16be(data, 0);
    b.max_dis_curt = u16be(data, 2);
    b.max_chr_pwr  = (float)(u16be(data, 4) * 0.1);
    b.max_dis_pwr  = (float)(u16be(data, 6) * 0.1);
    return b;
}

BmsAlarm decode_bms_alarm(const uint8_t data[8]) {
    BmsAlarm b;
    b.cell_ov = (data[0] >> 6) & 0x03;  b.cell_uv = (data[0] >> 4) & 0x03;
    b.cell_ot = (data[0] >> 2) & 0x03;  b.cell_ut = data[0] & 0x03;
    b.cell_lbk = (data[1] >> 7) & 0x01; b.cell_tbk = (data[1] >> 6) & 0x01;
    b.batt_dv  = (data[1] >> 4) & 0x03; b.batt_dt  = (data[1] >> 2) & 0x03;
    b.batt_ov  = data[1] & 0x03;
    b.batt_uv  = (data[2] >> 6) & 0x03; b.batt_oc  = (data[2] >> 4) & 0x03;
    b.batt_uc  = (data[2] >> 2) & 0x03; b.chrg_ocs = data[2] & 0x03;
    b.dsch_ocs = (data[3] >> 6) & 0x03; b.chrg_oct = (data[3] >> 4) & 0x03;
    b.dsch_oct = (data[3] >> 2) & 0x03; b.bsu_offline = data[3] & 0x03;
    b.bsu_fault = (data[4] >> 7) & 0x01; b.leak_oc = (data[4] >> 5) & 0x03;
    b.prechrg_fail = (data[4] >> 4) & 0x01; b.aux_fail = (data[4] >> 3) & 0x01;
    b.bmu_fail = (data[4] >> 2) & 0x01; b.vcu_offline = data[4] & 0x03;
    b.hvrel_fail = (data[5] >> 7) & 0x01; b.hall_break = (data[5] >> 6) & 0x01;
    const int all[] = {b.cell_ov, b.cell_uv, b.cell_ot, b.cell_ut, b.cell_lbk,
                       b.cell_tbk, b.batt_dv, b.batt_dt, b.batt_ov, b.batt_uv,
                       b.batt_oc, b.batt_uc, b.chrg_ocs, b.dsch_ocs, b.chrg_oct,
                       b.dsch_oct, b.bsu_offline, b.bsu_fault, b.leak_oc,
                       b.prechrg_fail, b.aux_fail, b.bmu_fail, b.vcu_offline,
                       b.hvrel_fail, b.hall_break};
    for (int v : all) if (v > b.max_level) b.max_level = v;
    return b;
}

BmsCellV decode_bms_cellv(const uint8_t data[8], int frame) {
    BmsCellV b;
    b.frame = frame;
    for (int i = 0; i < 4; ++i) b.mv[i] = u16be(data, i * 2);
    return b;
}

BmsCellT decode_bms_cellt(const uint8_t data[8], int frame) {
    BmsCellT b;
    b.frame = frame;
    for (int i = 0; i < 8; ++i) b.c[i] = data[i] - 40;
    return b;
}

// ─────────────── 科列 BMS 编码 (互逆) ──────────────────────────
std::array<uint8_t, 8> encode_bms_info(const BmsInfo &b) {
    std::array<uint8_t, 8> buf{};
    uint16_t v = (uint16_t)std::min(9000L, std::lround((double)b.voltage / 0.1));
    buf[0] = (uint8_t)(v >> 8); buf[1] = (uint8_t)(v & 0xFF);
    uint16_t i = (uint16_t)std::min(20000L, std::lround(((double)b.current + 1000.0) / 0.1));
    buf[2] = (uint8_t)(i >> 8); buf[3] = (uint8_t)(i & 0xFF);
    buf[4] = (uint8_t)(b.soc < 0 ? 0 : b.soc > 100 ? 100 : b.soc);
    buf[5] = (uint8_t)(b.soh < 0 ? 0 : b.soh > 100 ? 100 : b.soh);
    buf[6] = (uint8_t)(((b.state & 0x0F) << 4) | (b.alarm_level & 0x0F));
    buf[7] = (uint8_t)(b.life & 0xFF);
    return buf;
}

std::array<uint8_t, 8> encode_bms_maxv(const BmsMaxV &b) {
    std::array<uint8_t, 8> buf;
    buf.fill(0xFF);   // 未用字节 0xFF
    buf[0] = (uint8_t)(b.max_cell_mv >> 8); buf[1] = (uint8_t)(b.max_cell_mv & 0xFF);
    buf[2] = (uint8_t)(b.min_cell_mv >> 8); buf[3] = (uint8_t)(b.min_cell_mv & 0xFF);
    buf[4] = (uint8_t)(b.max_cell_no & 0xFF);
    buf[5] = (uint8_t)(b.min_cell_no & 0xFF);
    return buf;
}

std::array<uint8_t, 8> encode_bms_maxt(const BmsMaxT &b) {
    std::array<uint8_t, 8> buf{};
    buf[0] = (uint8_t)(b.max_temp + 40);
    buf[1] = (uint8_t)(b.min_temp + 40);
    buf[2] = (uint8_t)(b.max_temp_no & 0xFF);
    buf[3] = (uint8_t)(b.min_temp_no & 0xFF);
    if (b.cooling) buf[4] |= 0x01;   // 冷却 bit0 (其余位未定义置 0)
    if (b.heating) buf[5] |= 0x01;   // 加热 bit0
    buf[6] = buf[7] = 0xFF;          // 未用字节 0xFF
    return buf;
}

std::array<uint8_t, 8> encode_bms_relay(const BmsRelay &b) {
    std::array<uint8_t, 8> buf;
    buf.fill(0xFF);   // 未用字节 0xFF
    buf[0] = (uint8_t)(((b.pos & 0x03) << 6) | ((b.neg & 0x03) << 4)
                     | ((b.pre & 0x03) << 2) | (b.on_chr & 0x03));
    buf[1] = (uint8_t)((b.off_chr & 0x03) << 6);
    buf[2] = (uint8_t)(((b.chr_state & 0x0F) << 4) | (b.chr_comm ? 0x08 : 0)
                     | (b.chr_offcc2 ? 0x04 : 0) | (b.chr_oncc & 0x03));
    uint16_t v = (uint16_t)std::lround((double)b.chr_req_volt / 0.1);
    buf[4] = (uint8_t)(v >> 8); buf[5] = (uint8_t)(v & 0xFF);
    uint16_t i = (uint16_t)std::lround((double)b.chr_req_curr / 0.1);
    buf[6] = (uint8_t)(i >> 8); buf[7] = (uint8_t)(i & 0xFF);
    return buf;
}

std::array<uint8_t, 8> encode_bms_power(const BmsPower &b) {
    std::array<uint8_t, 8> buf{};
    buf[0] = (uint8_t)(b.max_chr_curt >> 8); buf[1] = (uint8_t)(b.max_chr_curt & 0xFF);
    buf[2] = (uint8_t)(b.max_dis_curt >> 8); buf[3] = (uint8_t)(b.max_dis_curt & 0xFF);
    uint16_t cp = (uint16_t)std::lround((double)b.max_chr_pwr / 0.1);
    buf[4] = (uint8_t)(cp >> 8); buf[5] = (uint8_t)(cp & 0xFF);
    uint16_t dp = (uint16_t)std::lround((double)b.max_dis_pwr / 0.1);
    buf[6] = (uint8_t)(dp >> 8); buf[7] = (uint8_t)(dp & 0xFF);
    return buf;
}

std::array<uint8_t, 8> encode_bms_alarm(const BmsAlarm &b) {
    std::array<uint8_t, 8> buf;
    buf.fill(0xFF);   // 未用字节 0xFF
    buf[0] = (uint8_t)(((b.cell_ov & 0x03) << 6) | ((b.cell_uv & 0x03) << 4)
                     | ((b.cell_ot & 0x03) << 2) | (b.cell_ut & 0x03));
    buf[1] = (uint8_t)(((b.cell_lbk & 0x01) << 7) | ((b.cell_tbk & 0x01) << 6)
                     | ((b.batt_dv & 0x03) << 4) | ((b.batt_dt & 0x03) << 2)
                     | (b.batt_ov & 0x03));
    buf[2] = (uint8_t)(((b.batt_uv & 0x03) << 6) | ((b.batt_oc & 0x03) << 4)
                     | ((b.batt_uc & 0x03) << 2) | (b.chrg_ocs & 0x03));
    buf[3] = (uint8_t)(((b.dsch_ocs & 0x03) << 6) | ((b.chrg_oct & 0x03) << 4)
                     | ((b.dsch_oct & 0x03) << 2) | (b.bsu_offline & 0x03));
    buf[4] = (uint8_t)(((b.bsu_fault & 0x01) << 7) | ((b.leak_oc & 0x03) << 5)
                     | ((b.prechrg_fail & 0x01) << 4) | ((b.aux_fail & 0x01) << 3)
                     | ((b.bmu_fail & 0x01) << 2) | (b.vcu_offline & 0x03));
    buf[5] = (uint8_t)(((b.hvrel_fail & 0x01) << 7) | ((b.hall_break & 0x01) << 6));
    return buf;
}

std::array<uint8_t, 8> encode_bms_cellv(const BmsCellV &b) {
    std::array<uint8_t, 8> buf{};
    for (int i = 0; i < 4; ++i) {
        buf[i * 2]     = (uint8_t)(b.mv[i] >> 8);
        buf[i * 2 + 1] = (uint8_t)(b.mv[i] & 0xFF);
    }
    return buf;
}

std::array<uint8_t, 8> encode_bms_cellt(const BmsCellT &b) {
    std::array<uint8_t, 8> buf{};
    for (int i = 0; i < 8; ++i) buf[i] = (uint8_t)(b.c[i] + 40);
    return buf;
}

// ─────────────── 编码 (与 Python 版公式一致) ──────────────────
std::array<uint8_t, 8> encode_mcu2vcu1(const McuStatus &s) {
    std::array<uint8_t, 8> b{};
    setU16le(b.data(), 0, (uint16_t)lround((s.speed_rpm + 10000.0) / 0.5));
    setU16le(b.data(), 16, (uint16_t)(s.torque_permil < 0 ? 0
                    : s.torque_permil > 65535 ? 65535 : s.torque_permil));
    setU8(b.data(), 32, (uint8_t)(s.mode & 0xFF));
    setBit(b.data(), 40, s.mcu_ready);
    setBit(b.data(), 41, s.precharge);
    setBit(b.data(), 55, s.selfcheck);
    setU8(b.data(), 56, (uint8_t)(s.error_level & 0x03));
    for (int i = 0; i < FAULT_COUNT; ++i)
        setBit(b.data(), FAULT_BITS[i], s.faults[i]);
    return b;
}

std::array<uint8_t, 8> encode_mcu2vcu2(const McuAnalog &a) {
    std::array<uint8_t, 8> b{};
    setU8(b.data(), 0, (uint8_t)lround(a.mcu_temp + 50.0));
    setU8(b.data(), 8, (uint8_t)lround(a.motor_temp + 50.0));
    setU16le(b.data(), 16, (uint16_t)lround(a.voltage / 0.1));
    setU16le(b.data(), 32, (uint16_t)lround((a.dc_current + 1600.0) / 0.1));
    setU16le(b.data(), 48, (uint16_t)lround((a.ac_current + 1600.0) / 0.1));
    return b;
}

std::array<uint8_t, 8> encode_vcu2mcu1(const VcuCmd &c) {
    std::array<uint8_t, 8> b{};
    setU16le(b.data(), 0, (uint16_t)lround((c.speed_limit + 10000.0) / 0.5));
    setU16le(b.data(), 16, (uint16_t)(c.torque_cmd < 0 ? 0
                    : c.torque_cmd > 65535 ? 65535 : c.torque_cmd));
    setU8(b.data(), 32, (uint8_t)(c.control_mode & 0xFF));
    setU8(b.data(), 40, (uint8_t)(c.gear & 0x03));
    return b;
}

std::array<uint8_t, 8> encode_bms2vcu(const BmsStatus &b) {
    std::array<uint8_t, 8> buf{};
    setU8(buf.data(), 0, (uint8_t)(b.soc < 0 ? 0 : b.soc > 100 ? 100 : b.soc));
    setU8(buf.data(), 8, (uint8_t)(b.soh < 0 ? 0 : b.soh > 100 ? 100 : b.soh));
    setU16le(buf.data(), 16, (uint16_t)lround(b.pack_voltage / 0.1));
    setU16le(buf.data(), 32, (uint16_t)lround((b.pack_current + 1600.0) / 0.1));
    setU8(buf.data(), 48, (uint8_t)lround(b.max_temp + 50.0));
    setU8(buf.data(), 56, b.faults);
    return buf;
}

std::array<uint8_t, 8> encode_vcudash(const VcuDash &d) {
    std::array<uint8_t, 8> buf{};
    setBit(buf.data(), 0, d.bspd);
    setBit(buf.data(), 1, d.brake_active);
    setU16le(buf.data(), 8, (uint16_t)lround(d.brake_pressure / 0.1));
    setU16le(buf.data(), 24, (uint16_t)lround(d.sector1 / 0.001));
    setU16le(buf.data(), 40, (uint16_t)lround(d.sector2 / 0.001));
    return buf;
}

} // namespace fsc

// ─────────────── 自测 (仅 -DSELF_TEST 编译) ──────────────────
#ifdef SELF_TEST
using namespace fsc;
namespace {

int g_fails = 0;

void check(const char *label, bool ok, const char *got, const char *want) {
    if (!ok) { ++g_fails; std::printf("  ✗ %s: 实际 %s, 期望 %s\n", label, got, want); }
    else     { std::printf("  ✓ %s\n", label); }
}

void checkF(const char *label, float got, float want) {
    char g[64], w[64];
    std::snprintf(g, 64, "%.6f", got);
    std::snprintf(w, 64, "%.6f", want);
    check(label, std::fabs(got - want) < 1e-4f, g, w);
}

void checkI(const char *label, int got, int want) {
    char g[32], w[32];
    std::snprintf(g, 32, "%d", got);
    std::snprintf(w, 32, "%d", want);
    check(label, got == want, g, w);
}

void checkB(const char *label, bool got, bool want) {
    check(label, got == want, got ? "true" : "false", want ? "true" : "false");
}

void checkBytes(const char *label, const std::array<uint8_t, 8> &got,
                const uint8_t want[8]) {
    bool ok = std::memcmp(got.data(), want, 8) == 0;
    char g[64] = "", w[64] = "";
    for (int i = 0; i < 8; ++i) {
        std::snprintf(g + i * 3, 64 - i * 3, "%02X ", got[i]);
        std::snprintf(w + i * 3, 64 - i * 3, "%02X ", want[i]);
    }
    check(label, ok, g, w);
}

} // namespace

int selfTest() {
    // ── 向量 1: MCU2VCU1 ──
    // speed=1000rpm raw=22000=0x55F0 -> F0 55; torque=600=0x258 -> 58 02
    // mode=2; MCU_Ready=1(bit40); OverCurrent=1(bit43); Error_All=1(bit56)
    const uint8_t v1[8] = {0xF0, 0x55, 0x58, 0x02, 0x02, 0x09, 0x00, 0x01};
    McuStatus s = decode_mcu2vcu1(v1, 1);
    checkF("V1 speed_rpm", s.speed_rpm, 1000.0f);
    checkI("V1 torque", s.torque_permil, 600);
    checkI("V1 mode", s.mode, 2);
    checkB("V1 mcu_ready", s.mcu_ready, true);
    checkB("V1 precharge", s.precharge, false);
    checkB("V1 foc", s.faults[FOC], true);
    checkB("V1 fov", s.faults[FOV], false);
    checkI("V1 error_level", s.error_level, 1);
    checkBytes("V1 encode 互逆", encode_mcu2vcu1(s), v1);

    // ── 向量 2: MCU2VCU2 ──
    // mcu_temp=50 -> 0x64; motor_temp=40 -> 0x5A; voltage=355.0 -> 3550=0x0DDE
    // dc=12.3A raw=16123=0x3EFB; ac=5.0A raw=16050=0x3EB2
    const uint8_t v2[8] = {0x64, 0x5A, 0xDE, 0x0D, 0xFB, 0x3E, 0xB2, 0x3E};
    McuAnalog a = decode_mcu2vcu2(v2, 1);
    checkF("V2 mcu_temp", a.mcu_temp, 50.0f);
    checkF("V2 motor_temp", a.motor_temp, 40.0f);
    checkF("V2 voltage", a.voltage, 355.0f);
    checkF("V2 dc_current", a.dc_current, 12.3f);
    checkF("V2 ac_current", a.ac_current, 5.0f);
    checkBytes("V2 encode 互逆", encode_mcu2vcu2(a), v2);

    // ── 向量 3: VCU2MCU1 ──
    // speed_limit=6000 raw=32000=0x7D00; torque_cmd=500=0x01F4; mode=1; gear=1
    const uint8_t v3[8] = {0x00, 0x7D, 0xF4, 0x01, 0x01, 0x01, 0x00, 0x00};
    VcuCmd c = decode_vcu2mcu1(v3, 1);
    checkF("V3 speed_limit", c.speed_limit, 6000.0f);
    checkI("V3 torque_cmd", c.torque_cmd, 500);
    checkI("V3 control_mode", c.control_mode, 1);
    checkI("V3 gear", c.gear, 1);
    checkBytes("V3 encode 互逆", encode_vcu2mcu1(c), v3);

    // ── 向量 4: BMS2VCU (扩展) ──
    // soc=85 -> 0x55; soh=95 -> 0x5F; pack_v=355.0 -> 3550=0x0DDE
    // pack_i=12.3 -> 16123=0x3EFB; max_temp=30 -> 80=0x50; faults=0x0B
    const uint8_t v4[8] = {0x55, 0x5F, 0xDE, 0x0D, 0xFB, 0x3E, 0x50, 0x0B};
    BmsStatus bm = decode_bms2vcu(v4);
    checkI("V4 soc", bm.soc, 85);
    checkI("V4 soh", bm.soh, 95);
    checkF("V4 pack_voltage", bm.pack_voltage, 355.0f);
    checkF("V4 pack_current", bm.pack_current, 12.3f);
    checkF("V4 max_temp", bm.max_temp, 30.0f);
    checkI("V4 faults", bm.faults, 0x0B);
    checkBytes("V4 encode 互逆", encode_bms2vcu(bm), v4);

    // ── 向量 5: VCU2DASH (扩展) ──
    // bspd=1(bit0) brake_active=1(bit1) -> byte0=0x03
    // brake=40.0 -> 400=0x0190 -> [90,01]; s1=25.5 -> 25500=0x639C; s2=0
    const uint8_t v5[8] = {0x03, 0x90, 0x01, 0x9C, 0x63, 0x00, 0x00, 0x00};
    VcuDash vd = decode_vcudash(v5);
    checkB("V5 bspd", vd.bspd, true);
    checkB("V5 brake_active", vd.brake_active, true);
    checkF("V5 brake_pressure", vd.brake_pressure, 40.0f);
    checkF("V5 sector1", vd.sector1, 25.5f);
    checkF("V5 sector2", vd.sector2, 0.0f);
    checkBytes("V5 encode 互逆", encode_vcudash(vd), v5);

    // ── 分发: 四组电机 ID ──
    const char *name = nullptr;
    int motor = 0;
    for (int m = 1; m <= 4; ++m) {
        bool ok = lookupId(MCU2VCU1_IDS[m - 1], &name, &motor);
        char g[48], w[48];
        std::snprintf(g, 48, "%s M%d", name, motor);
        std::snprintf(w, 48, "MCU2VCU1 M%d", m);
        check("dispatch lookup M1..M4", ok && std::strcmp(g, w) == 0, g, w);
    }
    check("未知 ID", !lookupId(0x123, &name, &motor), "false", "false");

    // ── 分发: BMS2VCU / VCU2DASH ──
    {
        McuStatus s; McuAnalog a; VcuCmd c; BmsStatus b; VcuDash d;
        bool ok = lookupId(BMS2VCU_ID, &name, &motor);
        check("lookup BMS2VCU", ok && std::strcmp(name, "BMS2VCU") == 0 && motor == 0,
              name, "BMS2VCU M0");
        check("decode BMS2VCU", decode_frame(BMS2VCU_ID, v4, &name, &s, &a, &c, &b, &d)
              && b.soc == 85, name, "BMS2VCU");
        ok = lookupId(VCU2DASH_ID, &name, &motor);
        check("lookup VCU2DASH", ok && std::strcmp(name, "VCU2DASH") == 0 && motor == 0,
              name, "VCU2DASH M0");
        check("decode VCU2DASH", decode_frame(VCU2DASH_ID, v5, &name, &s, &a, &c, &b, &d)
              && d.bspd, name, "VCU2DASH");
    }

    // ── 科列 BMS 真实协议 (Motorola 大端) ──
    // 向量 6: BMS_INFO 0x186040F3
    // voltage=355.0 -> 3550=0x0DDE; current=12.3 -> (12.3+1000)/0.1=10123=0x278B
    // soc=85; soh=95; state=5(运行) alarm_level=2 -> byte6=(5<<3)|2=0x2A; life=0x7F
    {
        const uint8_t v[8] = {0x0D, 0xDE, 0x27, 0x8B, 0x55, 0x5F, 0x52, 0x7F};
        BmsInfo bi = decode_bms_info(v);
        checkF("B6 voltage", bi.voltage, 355.0f);
        checkF("B6 current", bi.current, 12.3f);
        checkI("B6 soc", bi.soc, 85);
        checkI("B6 soh", bi.soh, 95);
        checkI("B6 state", bi.state, 5);
        checkI("B6 alarm_level", bi.alarm_level, 2);
        checkI("B6 life", bi.life, 0x7F);
        checkBytes("B6 encode 互逆", encode_bms_info(bi), v);
    }
    // 向量 7: BMS_MAXV 0x186140F3
    // max=3700mV=0x0E74; min=3600=0x0E10; no=12, no=3
    {
        const uint8_t b[8] = {0x0E, 0x74, 0x0E, 0x10, 0x0C, 0x03, 0xFF, 0xFF};
        BmsMaxV m = decode_bms_maxv(b);
        checkI("B7 max_cell_mv", m.max_cell_mv, 3700);
        checkI("B7 min_cell_mv", m.min_cell_mv, 3600);
        checkI("B7 max_no", m.max_cell_no, 12);
        checkI("B7 min_no", m.min_cell_no, 3);
        checkBytes("B7 encode 互逆", encode_bms_maxv(m), b);
    }
    // 向量 8: BMS_MAXT 0x186240F3
    // max=35 -> 75=0x4B; min=28 -> 68=0x44; no=1, no=2; cooling=1
    {
        const uint8_t b[8] = {0x4B, 0x44, 0x01, 0x02, 0x01, 0x00, 0xFF, 0xFF};
        BmsMaxT t = decode_bms_maxt(b);
        checkI("B8 max_temp", t.max_temp, 35);
        checkI("B8 min_temp", t.min_temp, 28);
        checkI("B8 max_no", t.max_temp_no, 1);
        checkI("B8 min_no", t.min_temp_no, 2);
        checkB("B8 cooling", t.cooling, true);
        checkB("B8 heating", t.heating, false);
        checkBytes("B8 encode 互逆", encode_bms_maxt(t), b);
    }
    // 向量 9: BMS_RELAY 0x186340F3
    // pos=1(闭) neg=1 pre=0 on_chr=0 -> byte0=0x50; off_chr=2 -> byte1=0x80
    // chr_state=2(恒流) comm=1 offcc2=0 oncc=1 -> byte2=0x29
    // chr_req_volt=300.0 -> 3000=0x0BB8; chr_req_curr=50.0 -> 500=0x01F4
    {
        const uint8_t b[8] = {0x50, 0x80, 0x29, 0xFF, 0x0B, 0xB8, 0x01, 0xF4};
        BmsRelay r = decode_bms_relay(b);
        checkI("B9 pos", r.pos, 1);
        checkI("B9 neg", r.neg, 1);
        checkI("B9 pre", r.pre, 0);
        checkI("B9 off_chr", r.off_chr, 2);
        checkI("B9 chr_state", r.chr_state, 2);
        checkB("B9 chr_comm", r.chr_comm, true);
        checkB("B9 chr_offcc2", r.chr_offcc2, false);
        checkI("B9 chr_oncc", r.chr_oncc, 1);
        checkF("B9 chr_req_volt", r.chr_req_volt, 300.0f);
        checkF("B9 chr_req_curr", r.chr_req_curr, 50.0f);
        checkBytes("B9 encode 互逆", encode_bms_relay(r), b);
    }
    // 向量 10: BMS_POWER 0x186440F3
    // chr_curt=100=0x0064; dis_curt=200=0x00C8; chr_pwr=30.0 -> 300=0x012C; dis_pwr=60.0 -> 600=0x0258
    {
        const uint8_t b[8] = {0x00, 0x64, 0x00, 0xC8, 0x01, 0x2C, 0x02, 0x58};
        BmsPower p = decode_bms_power(b);
        checkI("B10 max_chr_curt", p.max_chr_curt, 100);
        checkI("B10 max_dis_curt", p.max_dis_curt, 200);
        checkF("B10 max_chr_pwr", p.max_chr_pwr, 30.0f);
        checkF("B10 max_dis_pwr", p.max_dis_pwr, 60.0f);
        checkBytes("B10 encode 互逆", encode_bms_power(p), b);
    }
    // 向量 11: BMS_ALARM 0x186540F3
    // cell_ov=1 cell_ot=2 -> byte0=0x48; batt_dv=1 -> byte1=0x10
    // batt_uv=3 -> byte2=0xC0; dsch_ocs=2 -> byte3=0x80; vcu_offline=1 -> byte4=0x01; hvrel_fail=1 -> byte5=0x80
    {
        const uint8_t b[8] = {0x48, 0x10, 0xC0, 0x80, 0x01, 0x80, 0xFF, 0xFF};
        BmsAlarm al = decode_bms_alarm(b);
        checkI("B11 cell_ov", al.cell_ov, 1);
        checkI("B11 cell_ot", al.cell_ot, 2);
        checkI("B11 batt_dv", al.batt_dv, 1);
        checkI("B11 batt_uv", al.batt_uv, 3);
        checkI("B11 dsch_ocs", al.dsch_ocs, 2);
        checkI("B11 vcu_offline", al.vcu_offline, 1);
        checkI("B11 hvrel_fail", al.hvrel_fail, 1);
        checkI("B11 max_level", al.max_level, 3);
        checkBytes("B11 encode 互逆", encode_bms_alarm(al), b);
    }
    // 向量 12: BMS_CELLV 0x180050F3 (frame 0)
    // 3700/3690/3680/3670 mV
    {
        const uint8_t b[8] = {0x0E, 0x74, 0x0E, 0x6A, 0x0E, 0x60, 0x0E, 0x56};
        BmsCellV cv = decode_bms_cellv(b, 0);
        checkI("B12 frame", cv.frame, 0);
        checkI("B12 cell0", cv.mv[0], 3700);
        checkI("B12 cell1", cv.mv[1], 3690);
        checkI("B12 cell2", cv.mv[2], 3680);
        checkI("B12 cell3", cv.mv[3], 3670);
        checkBytes("B12 encode 互逆", encode_bms_cellv(cv), b);
    }
    // 向量 13: BMS_CELLT 0x185050F3 (frame 0)
    // 8 个温度 23~30℃
    {
        const uint8_t b[8] = {0x46, 0x45, 0x44, 0x43, 0x42, 0x41, 0x40, 0x3F};
        BmsCellT ct = decode_bms_cellt(b, 0);
        checkI("B13 temp0", ct.c[0], 30);
        checkI("B13 temp7", ct.c[7], 23);
        checkBytes("B13 encode 互逆", encode_bms_cellt(ct), b);
    }
    // ── BMS ID 识别 ──
    {
        const char *bn = nullptr;
        int fr = -1;
        check("BMS_INFO 识别", lookupBmsId(BMS_INFO_ID, &bn, &fr)
              && std::strcmp(bn, "BMS_INFO") == 0, bn, "BMS_INFO");
        check("BMS_MAXV 识别", lookupBmsId(BMS_MAXV_ID, &bn, &fr)
              && std::strcmp(bn, "BMS_MAXV") == 0, bn, "BMS_MAXV");
        check("BMS_MAXT 识别", lookupBmsId(BMS_MAXT_ID, &bn, &fr)
              && std::strcmp(bn, "BMS_MAXT") == 0, bn, "BMS_MAXT");
        check("BMS_RELAY 识别", lookupBmsId(BMS_RELAY_ID, &bn, &fr)
              && std::strcmp(bn, "BMS_RELAY") == 0, bn, "BMS_RELAY");
        check("BMS_POWER 识别", lookupBmsId(BMS_POWER_ID, &bn, &fr)
              && std::strcmp(bn, "BMS_POWER") == 0, bn, "BMS_POWER");
        check("BMS_ALARM 识别", lookupBmsId(BMS_ALARM_ID, &bn, &fr)
              && std::strcmp(bn, "BMS_ALARM") == 0, bn, "BMS_ALARM");
        check("CELLV frame0", lookupBmsId(0x180050F3, &bn, &fr)
              && std::strcmp(bn, "BMS_CELLV") == 0 && fr == 0, bn, "BMS_CELLV f0");
        check("CELLV frame0x4F", lookupBmsId(0x184F50F3, &bn, &fr)
              && std::strcmp(bn, "BMS_CELLV") == 0 && fr == 0x4F, bn, "BMS_CELLV f4F");
        check("CELLT frame0", lookupBmsId(0x185050F3, &bn, &fr)
              && std::strcmp(bn, "BMS_CELLT") == 0 && fr == 0, bn, "BMS_CELLT f0");
        check("CELLT frame0x30", lookupBmsId(0x188050F3, &bn, &fr)
              && std::strcmp(bn, "BMS_CELLT") == 0 && fr == 0x30, bn, "BMS_CELLT f30");
        // 0x189050F3: CELLV 域 f=0x90>0x4F, CELLT 域 f=0x40>0x30 → 均越界
        check("CELLV/CELLT 越界拒绝", !lookupBmsId(0x189050F3, &bn, &fr), "false", "false");
        check("未知 ID 拒绝", !lookupBmsId(0x12345678, &bn, &fr), "false", "false");
        check("lookupId 识别 BMS_INFO", lookupId(BMS_INFO_ID, &name, &motor)
              && std::strcmp(name, "BMS_INFO") == 0 && motor == 0, name, "BMS_INFO M0");
    }

    std::printf("\n%s\n", g_fails == 0 ? "全部通过 ✅" : "有失败 ❌");
    return g_fails == 0 ? 0 : 1;
}

int main() {
    std::printf("can_protocol C++ 自测:\n");
    return selfTest();
}
#endif // SELF_TEST
