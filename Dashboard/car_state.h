// FS Dashboard — 中间软件层: 车辆状态管理 (CarState)
// ===================================================
// 位于 CAN 读取层与显示层之间, 职责:
//
//   1. 数据聚合   — 保存 4 个电机各自的最新状态 (MotorState[4])
//   2. 电机仲裁   — 自动选择"最新活跃"电机 / 固定电机
//   3. 派生计算   — rpm→km/h, V×A→kW, HV READY 判定
//   4. 故障诊断   — 故障位 → 名称/描述, 综合 error_level
//   5. 数据新鲜度 — 各报文 age, data_alive 判定 (收不到帧报警)
//   6. 数据记录   — CAN 数据 CSV 日志 (赛道后分析)
//   7. 能量推荐   — 功率积分/按圈结算 → 推荐每圈能耗 (energy.h, 算法预留)
//   8. 线程安全   — CAN 线程写入, 显示线程只读快照
//
// 使用:
//   CAN层:  carState.onMcuStatus(motor, s);  carState.onMcuAnalog(motor, a);
//  显示层:  auto snap = carState.snapshot();   // 一次拷贝, 无锁渲染
#pragma once

#include "can_protocol.h"
#include "energy.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>

namespace fsc {

// ─────────────────────────── 单电机最近状态 ───────────────────────────
struct MotorState {
    bool   valid = false;
    double speed_rpm = 0.0;
    int    torque_permil = 0;
    int    mode = 0;
    bool   mcu_ready = false, precharge = false, selfcheck = false;
    int    error_level = 0;
    std::array<bool, FAULT_COUNT> faults{};
    double mcu_temp = 0.0, motor_temp = 0.0;
    double voltage = 0.0, dc_current = 0.0, ac_current = 0.0;
    double t_vcu1 = 0.0, t_vcu2 = 0.0;   // 各报文最近帧时刻 (monotonic 秒)
    double t_last = 0.0;                 // 任一帧最近时刻
};

// ─────────────────────────── 显示层只读快照 ───────────────────────────
// 字段名与旧 DashData 兼容, 渲染层改动最小; 含中间层派生结果。
struct MayaTelemetry {
    double rpm = 0, voltage = 0, power = 0, inverter_temp = 0, motor_temp = 0;
    double feedback_time = -1, temperature_time = -1;
    int dtc1 = 0, dtc2 = 0;
    bool feedback_live = false, temperature_live = false;
};

struct CarSnapshot {
    double average_battery_kw = 0.0, power_sample_seconds = 0.0;
    MayaTelemetry maya;
    bool bms_voltage_live = false, bms_temperature_live = false, bms_alarm_live = false;

    int    active_motor = 1;
    double speed_rpm = 0.0, speed_kmh = 0.0;
    double torq = 0.0;                 // 扭矩 ‰
    double mtr_temp = 35.0, mcu_temp = 50.0;
    double vdc = 355.0, idc = 0.0;
    double soc = 85.0;
    int    soh = 95;                       // BMS 健康度
    double pack_voltage = 0.0;             // BMS 电池组电压
    double pack_current = 0.0;             // BMS 电池组电流
    double bms_max_temp = 0.0;             // BMS 最高温度
    uint8_t bms_faults = 0;                // BMS 故障标志 (旧占位)
    // ── 科列 BMS 真实协议 (V2.2) ──
    int    bms_state = 0;                  // 电池状态 1休眠 2自检 3待机 4预充 5运行 6关机 7故障
    int    bms_alarm_level = 0;            // BMS 告警等级 0无 1~4
    int    bms_life = 0;                   // 通信心跳
    double bms_min_temp = 0.0;             // BMS 最低温度
    double cell_v_max = 0.0;               // 最高单体电压 (mV)
    double cell_v_min = 0.0;               // 最低单体电压 (mV)
    int    cell_v_max_no = 0, cell_v_min_no = 0;   // 对应序号
    int    cell_t_max_no = 0, cell_t_min_no = 0;   // 温度序号
    double bms_max_chr_curt = 0, bms_max_dis_curt = 0;  // 充放电限流 A
    double bms_max_chr_pwr = 0, bms_max_dis_pwr = 0;    // 充放电限功率 kW
    bool   bms_pos_rly = false, bms_neg_rly = false;    // 总正/总负继电器闭合
    bool   bms_pre_rly = false;            // 预充继电器闭合
    int    bms_chr_state = 0;              // 充电状态 0停止 1进入 2恒流 3涓充 4完成
    bool   bms_cooling = false, bms_heating = false;    // 冷却/加热
    BmsAlarm bms_alarm{};                  // 告警详情 (BMS_HCU_ALARM)
    double bms_age = -1.0;                 // BMS 数据新鲜度 (秒), -1 = 从未收到
    bool   bms_alive = false;              // BMS 通信正常 (INFO 10ms 心跳)
    double lap = 0.0, gx = 0.0, gy = -1.0;   // 辅助量: 圈速/G力 (非CAN)
    double brake_pressure = 0.0;             // 制动压力 bar (传感器/后续DBC)
    double sector1 = 0, sector2 = 0, sector3 = 0;   // 赛段时间
    bool s1_ok = true, s2_ok = false, s3_ok = false;
    bool hv_ready = true, mcu_rdy = true, prchg = true;
    bool foc = false, fov = false, fuv = false, fop = false;
    bool fmt = false, fit = false, frs = false, fbspd = false;  // BSPD 独立来源
    std::array<bool, FAULT_COUNT> faults{};  // 结构化故障位 (与 bool 字段同步)
    int  error_level = 0;                    // MCU 综合报警等级 (DBC)
    int  alarm_level = 0;                    // 派生告警等级: max(error_level, 有故障?1:0)
    int  mode = 0;
    double vcu1_age = -1.0, vcu2_age = -1.0; // 报文 age (秒), -1 = 从未收到
    bool   data_alive = false;               // 最近窗口内有帧
    uint64_t rx_total = 0;
    double   rx_rate = 0.0;
    int    motor_count = 0;                  // 正在通信的电机数
    EnergyInfo energy;                       // 能量推荐 (见 energy.h, 算法预留)
};

// ─────────────────────────── 故障诊断描述 ───────────────────────────
const char *faultName(Fault f);   // 短标签, 如 "OC"
const char *faultDesc(Fault f);   // 中文描述, 如 "过流"

// ─────────────────────────── 中间层主体 ───────────────────────────
class CarState {
public:
    CarState() = default;

    // ── CAN 层写入 ──
    void onMcuStatus(int motor, const McuStatus &s);   // MCU2VCU1
    void onMotorSpeed(int motor, double rpm);
    void onMayaFrame(uint32_t id, const uint8_t *data);
    void onMcuAnalog(int motor, const McuAnalog &a);   // MCU2VCU2
    void onBms(const BmsStatus &b);                    // BMS2VCU (旧占位)
    // ── 科列 BMS 真实协议 (V2.2) ──
    void onBmsInfo(const BmsInfo &b);                  // BMS_HCU_INFO  @10ms
    void onBmsMaxV(const BmsMaxV &b);                  // BMS_HCU_MAXV  @250ms
    void onBmsMaxT(const BmsMaxT &b);                  // BMS_HCU_MAXT  @500ms
    void onBmsRelay(const BmsRelay &b);                // BMS_HCU_RELAY @500ms
    void onBmsPower(const BmsPower &b);                // BMS_HCU_POWER @100ms
    void onBmsAlarm(const BmsAlarm &b);                // BMS_HCU_ALARM @1s/event
    void onBmsCellV(const BmsCellV &b);                // BMS_HCU_CELLV @100ms
    void onBmsCellT(const BmsCellT &b);                // BMS_HCU_CELLT @100ms
    void onVcuDash(const VcuDash &d);                  // VCU2DASH (BSPD/制动/赛段)
    void onFrameRx();                                  // 每帧统计 (速率)

    // ── 显示层读取 ──
    CarSnapshot snapshot() const;                 // 线程安全
    bool dataAlive(double window = 1.0) const;    // 最近 window 秒有帧

    // ── 配置 ──
    void setActiveMotor(int m) { active_motor_ = m; }        // 0=自动 1~4=固定
    int  activeMotor() const { return active_motor_; }
    void setKmhPerRpm(double k) { kmh_per_rpm_ = k; }
    double kmhPerRpm() const { return kmh_per_rpm_; }
    void setSoc(double s);                                   // 来自 BMS (暂无 DBC)
    void setAux(double lap, double gx, double gy);           // 圈速/G力 (外部)
    void setBrake(double bar);                               // 制动压力 (传感器)
    void setSectors(double s1, double s2, double s3,
                    bool ok1, bool ok2, bool ok3);           // 赛段 (计时系统)
    void setBspdFault(bool on);                              // BSPD 故障 (独立)

    // ── 能量推荐 (算法预留, 见 energy.h) ──
    void notifyLapComplete();                // 圈计时器每过线调用 → 按圈结算能耗
    void setTrackTotalLaps(int n) { energy_.setTotalLaps(n); }   // 赛道总圈数
    void setBatteryKwh(double k) { energy_.setBatteryKwh(k); }   // 电池容量

    // ── 数据记录 (赛道后分析) ──
    bool openLog(const std::string &path);   // CSV 追加模式
    void closeLog();

    // ── 统计 ──
    uint64_t rxTotal() const { return rx_total_.load(); }
    double   rxRate() const { return rx_rate_.load(); }

private:
    void fillSnapshotLocked(CarSnapshot &snap) const;
    static double nowSec();
    void logFrameLocked(const char *name, int motor,
                        const McuStatus *s, const McuAnalog *a);

    mutable std::mutex mtx_;
    std::array<MotorState, 4> motors_;
    int    active_motor_ = 0;            // 0 = 自动
    double kmh_per_rpm_ = 0.012;
    double soc_ = 85.0, lap_ = 0.0, gx_ = 0.0, gy_ = -1.0;
    int    soh_ = 95;
    double pack_v_ = 0.0, pack_i_ = 0.0, bms_temp_ = 0.0;
    uint8_t bms_faults_ = 0;
    // ── 科列 BMS 真实协议状态 ──
    int    bms_state_ = 0, bms_alarm_level_ = 0, bms_life_ = 0;
    double bms_min_temp_ = 0.0;
    double cell_v_max_ = 0.0, cell_v_min_ = 0.0;
    int    cell_v_max_no_ = 0, cell_v_min_no_ = 0;
    int    cell_t_max_no_ = 0, cell_t_min_no_ = 0;
    double bms_max_chr_curt_ = 0, bms_max_dis_curt_ = 0;
    double bms_max_chr_pwr_ = 0, bms_max_dis_pwr_ = 0;
    bool   bms_pos_rly_ = false, bms_neg_rly_ = false, bms_pre_rly_ = false;
    int    bms_chr_state_ = 0;
    bool   bms_cooling_ = false, bms_heating_ = false;
    BmsAlarm bms_alarm_{};
    double bms_last_t_ = 0.0;            // BMS 最近帧时刻 (info 心跳)
    double brake_ = 0.0;
    double s1_ = 0, s2_ = 0, s3_ = 0;
    bool s1ok_ = true, s2ok_ = false, s3ok_ = false, bspd_ = false;
    std::atomic<uint64_t> rx_total_{0};
    std::atomic<double>   rx_rate_{0.0};
    double rate_t0_ = 0.0, rx_n_ = 0;
    double last_any_t_ = 0.0;            // 最近任一相关帧时刻
    MayaTelemetry maya_;
    double battery_kw_seconds_ = 0.0, battery_sample_seconds_ = 0.0;
    double previous_battery_kw_ = 0.0;
    double bms_voltage_time_ = -1, bms_temperature_time_ = -1, bms_alarm_time_ = -1;
    EnergyManager energy_;               // 能量推荐 (功率积分/按圈结算)
    FILE  *logf_ = nullptr;
};

} // namespace fsc
