// FS Dashboard — MH1000 MCU / RapidECU_U3 VCU CAN 报文解析 (C++)
// =============================================================
// 依据 ECU_MCU_SUMMARY.md 归纳的 H38 DBC 定义:
//   MCU2VCU1  MCU->VCU  0x8CFE7CEF (M1) 转速/扭矩/模式/就绪/预充/故障/Error_All
//   MCU2VCU2  MCU->VCU  0x8CFEEEEF (M1) 双温度/母线电压/交直流电流
//   VCU2MCU1  VCU->MCU  0x88BC3CA1 (M1) 转速限制/扭矩指令/控制模式/档位
// 四组电机各一套 ID (M1~M4); 8 字节标准帧, 29 位扩展 ID, Intel(小端) 位布局。
// 编码函数与解码严格互逆, 供 can_sim.cpp 使用, 与 can_protocol.py 字节级一致。
//
// 自测:  g++ -DSELF_TEST -std=c++17 -O2 -o can_protocol_test can_protocol.cpp
//        ./can_protocol_test
#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace fsc {

// ─────────────────────────── CAN ID 映射 ───────────────────────────
// 电机号 1..4 -> arbitration ID
// ⚠️ 实测修正 (2026-08-04, can0→can0 回环): 文档/DBC 中的 0x8CFE7CEF 等
//    超出 29 位扩展帧上限 0x1FFFFFFF (32 位打包, 高位为 EFF 标志), CAN
//    控制器收发时截断为低 29 位, 线上真实 ID 为 0x0CFE7CEF 等。
constexpr std::array<uint32_t, 4> MCU2VCU1_IDS = {
    0x0CFE7CEF, 0x0CB9CCAF, 0x0CFE7BEF, 0x0CFE79EF};
constexpr std::array<uint32_t, 4> MCU2VCU2_IDS = {
    0x0CFEEEEF, 0x0CB5C2AF, 0x0CFEE2EF, 0x0CFEE0EF};
constexpr std::array<uint32_t, 4> VCU2MCU1_IDS = {
    0x08BC3CA1, 0x08B46721, 0x08BC4CA1, 0x08BC7CA1};

// ⚠️ 以下报文为测试平台/仪表盘扩展定义 (实车 DBC 未知, ID 与位域为占位):
//   BMS2VCU  BMS->VCU  0x18FF50E5  电池 SOC/SOH/电压/电流/最高温度/故障 (旧占位)
//   VCU2DASH VCU->仪表 0x18FFD1E5  BSPD/制动压力/赛段时间
constexpr uint32_t BMS2VCU_ID  = 0x18FF50E5;
constexpr uint32_t VCU2DASH_ID = 0x18FFD1E5;

// ═══════════════ 科列 BMS 真实协议 (J1939 PDU2 / Motorola 大端) ═══════════════
// 依据 ~/Downloads/科列技术BMS系统信息服务通信协议V2.2.xls:
//   CAN 2.0B 29 位扩展 ID, 250kbps, 高字节在前, 未用字节 0xFF
//   BMS 向整车 CAN 广播, 各设备自行读取
constexpr uint32_t BMS_INFO_ID   = 0x186040F3;  // 总压/总流/SOC/SOH/状态/告警等级/心跳 @10ms
constexpr uint32_t BMS_MAXV_ID   = 0x186140F3;  // 最高/最低单体电压+序号 @250ms
constexpr uint32_t BMS_MAXT_ID   = 0x186240F3;  // 最高/最低温度+序号/冷却/加热 @500ms
constexpr uint32_t BMS_RELAY_ID  = 0x186340F3;  // 继电器/充电状态/充电请求V/I @500ms
constexpr uint32_t BMS_POWER_ID  = 0x186440F3;  // 充放电限流/限功率 @100ms
constexpr uint32_t BMS_ALARM_ID  = 0x186540F3;  // 24 告警位 @1s/事件
constexpr uint32_t BMS_CELLV_BASE = 0x180050F3; // 单体电压 每帧4个×16bit mV (PF=0x00~0x4F)
constexpr uint32_t BMS_CELLT_BASE = 0x185050F3; // 单体温度 每帧8个×8bit ℃ (PF=0x50~0x80)

// BMS_HCU_INFO 0x186040F3 @10ms
struct BmsInfo {
    float voltage = 0.0f;           // 总电压 ×0.1V, offset 0     (0~900V)
    float current = 0.0f;           // 总电流 ×0.1A, offset -1000 (-1000~+1000A)
    int   soc = 0;                  // SOC ×1 (0~100%)
    int   soh = 0;                  // SOH ×1 (0~100%)
    int   state = 0;                // 1休眠 2自检 3待机 4预充 5运行 6关机 7故障
    int   alarm_level = 0;          // 告警等级 0无 1~4级
    int   life = 0;                 // 通信心跳 0~255 循环递增
};

// BMS_HCU_MAXV 0x186140F3 @250ms
struct BmsMaxV {
    int max_cell_mv = 0;            // 最高单体电压 mV
    int min_cell_mv = 0;            // 最低单体电压 mV
    int max_cell_no = 0;            // 序号
    int min_cell_no = 0;
};

// BMS_HCU_MAXT 0x186240F3 @500ms
struct BmsMaxT {
    int max_temp = 0;               // 最高温度 ℃ (offset -40)
    int min_temp = 0;               // 最低温度 ℃
    int max_temp_no = 0, min_temp_no = 0;
    bool cooling = false;           // 冷却控制 0停止 1启动
    bool heating = false;           // 加热控制
};

// BMS_HCU_RELAY 0x186340F3 @500ms
struct BmsRelay {
    int pos = 0, neg = 0;           // 总正/总负继电器 0开 1闭 2故障
    int pre = 0;                    // 预充继电器
    int on_chr = 0, off_chr = 0;    // 慢充/快充继电器
    int chr_state = 0;              // 充电状态 0停止 1进入 2恒流 3涓充 4完成
    bool chr_comm = false;          // 充电机在线
    bool chr_offcc2 = false;        // 快充连接确认
    int  chr_oncc = 0;              // 慢充连接 0未 1:220Ω 2:680Ω 3:未知
    float chr_req_volt = 0.0f;      // 充电请求电压 ×0.1V
    float chr_req_curr = 0.0f;      // 充电请求电流 ×0.1A
};

// BMS_HCU_POWER 0x186440F3 @100ms
struct BmsPower {
    int   max_chr_curt = 0;         // 最大允许充电电流 A
    int   max_dis_curt = 0;         // 最大允许放电电流 A
    float max_chr_pwr = 0.0f;       // 最大允许充电功率 ×0.1kW
    float max_dis_pwr = 0.0f;       // 最大允许放电功率 ×0.1kW
};

// BMS_HCU_ALARM 0x186540F3 @1s/事件 (每个信号 0无 1~4级, 部分仅 0/1)
struct BmsAlarm {
    int cell_ov = 0, cell_uv = 0, cell_ot = 0, cell_ut = 0;     // 单格过压/欠压/高温/低温
    int cell_lbk = 0, cell_tbk = 0;                             // 单格电压/温度断线
    int batt_dv = 0, batt_dt = 0;                               // 压差/温差过大
    int batt_ov = 0, batt_uv = 0;                               // 整组过压/欠压
    int batt_oc = 0, batt_uc = 0;                               // SOC 过高/过低
    int chrg_ocs = 0, dsch_ocs = 0;                             // 稳态充电/放电过流
    int chrg_oct = 0, dsch_oct = 0;                             // 瞬态充电/放电过流
    int bsu_offline = 0, bsu_fault = 0;                         // BSU 离线/均衡故障
    int leak_oc = 0;                                            // 漏电流超限
    int prechrg_fail = 0, aux_fail = 0, bmu_fail = 0;           // 预充失败/继电器故障/BMU故障
    int vcu_offline = 0;                                        // HCU 通信超时
    int hvrel_fail = 0, hall_break = 0;                         // 高压异常/霍尔断线
    int max_level = 0;              // 派生: 所有告警的最高等级
};

// BMS_HCU_CELLV 0x180050F3 + frame<<16 (frame=0x00~0x4F) @100ms
struct BmsCellV {
    int frame = 0;                  // 帧号 (0 起), 电池序号 = frame*4 + i
    std::array<uint16_t, 4> mv{};   // 4 个单体电压 (mV, 大端)
};

// BMS_HCU_CELLT 0x185050F3 + frame<<16 (frame=0x00~0x30) @100ms
struct BmsCellT {
    int frame = 0;                  // 帧号 (0 起), 温度序号 = frame*8 + i
    std::array<int, 8> c{};         // 8 个温度 (℃, offset -40)
};

// 反查: 已知 arbitration_id, 输出报文名与电机号 (1..4; BMS/VCU2DASH 为 0),
//       未知返回 false
bool lookupId(uint32_t id, const char **name, int *motor);

// ─────────────────────────── 故障位定义 ────────────────────────────
// 顺序与 can_protocol.py 的 FAULT_BITS 一致 (位 42..49)
enum Fault : int {
    FRS = 0,   // Resolve_Error    旋变故障
    FOC = 1,   // OverCurrent_error 过流
    FOV = 2,   // OverVoltage_error 过压
    F12 = 3,   // 12V_error        12V/24V 异常
    FUV = 4,   // LowVoltage_error 欠压
    FOP = 5,   // OverPower_error  功率过载
    FMT = 6,   // MCU_Temp_error   控制器过温
    FIT = 7,   // MotorTemp_error  电机过温
    FAULT_COUNT = 8,
};
constexpr const char *FAULT_NAMES[FAULT_COUNT] = {
    "RS", "OC", "OV", "12V", "UV", "OP", "MT", "IT"};

// 每个故障的 DBC 信号起始位
constexpr std::array<uint8_t, FAULT_COUNT> FAULT_BITS = {42, 43, 44, 45, 46, 47, 48, 49};

// ─────────────────────────── 解码结果 ──────────────────────────────
struct McuStatus {                    // MCU2VCU1
    int   motor = 1;
    float speed_rpm = 0.0f;           // ×0.5, -10000
    int   torque_permil = 0;          // ×1, 0
    int   mode = 0;
    bool  mcu_ready = false;
    bool  precharge = false;
    bool  selfcheck = false;
    int   error_level = 0;            // ×1, 0 (0~3)
    std::array<bool, FAULT_COUNT> faults{};
};

struct McuAnalog {                    // MCU2VCU2
    int   motor = 1;
    float mcu_temp = 0.0f;            // ×1, -50
    float motor_temp = 0.0f;          // ×1, -50
    float voltage = 0.0f;             // ×0.1, 0
    float dc_current = 0.0f;          // ×0.1, -1600
    float ac_current = 0.0f;          // ×0.1, -1600
};

struct VcuCmd {                       // VCU2MCU1 (下行, 仪表盘只记录)
    int   motor = 1;
    float speed_limit = 0.0f;         // ×0.5, -10000
    int   torque_cmd = 0;
    int   control_mode = 0;
    int   gear = 0;                   // 0=N 1=D 2=R
    const char *gearName() const;
};

struct BmsStatus {                    // BMS2VCU (扩展: 电池)
    int   soc = 85;                   // ×1, 0      (0~100%)
    int   soh = 95;                   // ×1, 0      (0~100%)
    float pack_voltage = 355.0f;      // ×0.1, 0    (0~1000 V)
    float pack_current = 0.0f;        // ×0.1, -1600
    float max_temp = 30.0f;           // ×1, -50    (°C)
    uint8_t faults = 0;               // bit0=过温 bit1=欠压 bit2=过压 bit3=通信
};

struct VcuDash {                      // VCU2DASH (扩展: VCU→仪表盘)
    bool  bspd = false;               // byte0 bit0  BSPD 故障
    bool  brake_active = false;       // byte0 bit1  制动激活
    float brake_pressure = 0.0f;      // byte1-2 ×0.1 (bar)
    float sector1 = 0.0f;             // byte3-4 ×0.001 (s)
    float sector2 = 0.0f;             // byte5-6 ×0.001 (s)
};

// ─────────────────────────── 解码 ──────────────────────────────────
// data 必须为 8 字节
McuStatus decode_mcu2vcu1(const uint8_t data[8], int motor = 1);
McuAnalog decode_mcu2vcu2(const uint8_t data[8], int motor = 1);
VcuCmd    decode_vcu2mcu1(const uint8_t data[8], int motor = 1);
BmsStatus decode_bms2vcu(const uint8_t data[8]);
VcuDash   decode_vcudash(const uint8_t data[8]);

// 按 ID 分发; 返回 true 且通过 out 输出 (name, 解码结果)
// 未知 ID 返回 false
bool decode_frame(uint32_t id, const uint8_t data[8],
                  const char **name, McuStatus *s, McuAnalog *a,
                  VcuCmd *c, BmsStatus *b, VcuDash *d);

// ─────────────── 科列 BMS 真实协议 (Motorola 大端) ───────────────
// 识别 BMS 报文: 返回报文名 ("BMS_INFO"/"BMS_MAXV"/"BMS_MAXT"/"BMS_RELAY"/
// "BMS_POWER"/"BMS_ALARM"/"BMS_CELLV"/"BMS_CELLT"), CELLV/CELLT 输出帧号
bool lookupBmsId(uint32_t id, const char **name, int *frame);

BmsInfo  decode_bms_info(const uint8_t data[8]);
BmsMaxV  decode_bms_maxv(const uint8_t data[8]);
BmsMaxT  decode_bms_maxt(const uint8_t data[8]);
BmsRelay decode_bms_relay(const uint8_t data[8]);
BmsPower decode_bms_power(const uint8_t data[8]);
BmsAlarm decode_bms_alarm(const uint8_t data[8]);
BmsCellV decode_bms_cellv(const uint8_t data[8], int frame);
BmsCellT decode_bms_cellt(const uint8_t data[8], int frame);

// 编码 (互逆, 供 test_bench / can_sim 模拟)
std::array<uint8_t, 8> encode_bms_info(const BmsInfo &b);
std::array<uint8_t, 8> encode_bms_maxv(const BmsMaxV &b);
std::array<uint8_t, 8> encode_bms_maxt(const BmsMaxT &b);
std::array<uint8_t, 8> encode_bms_relay(const BmsRelay &b);
std::array<uint8_t, 8> encode_bms_power(const BmsPower &b);
std::array<uint8_t, 8> encode_bms_alarm(const BmsAlarm &b);
std::array<uint8_t, 8> encode_bms_cellv(const BmsCellV &b);
std::array<uint8_t, 8> encode_bms_cellt(const BmsCellT &b);

// ─────────────────────────── 编码 (互逆) ───────────────────────────
std::array<uint8_t, 8> encode_mcu2vcu1(const McuStatus &s);
std::array<uint8_t, 8> encode_mcu2vcu2(const McuAnalog &a);
std::array<uint8_t, 8> encode_vcu2mcu1(const VcuCmd &c);
std::array<uint8_t, 8> encode_bms2vcu(const BmsStatus &b);
std::array<uint8_t, 8> encode_vcudash(const VcuDash &d);

} // namespace fsc
