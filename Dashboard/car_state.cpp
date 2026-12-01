// FS Dashboard — CarState 中间层实现
#include "car_state.h"

#include <algorithm>
#include <cstring>
#include <ctime>

namespace fsc {

// ─────────────────────────── 工具 ───────────────────────────
double CarState::nowSec() {
    struct timespec ts;
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

const char *faultName(Fault f) {
    static const char *n[FAULT_COUNT] = {
        "RS", "OC", "OV", "12V", "UV", "OP", "MT", "IT"};
    return (f >= 0 && f < FAULT_COUNT) ? n[f] : "?";
}

const char *faultDesc(Fault f) {
    static const char *d[FAULT_COUNT] = {
        "旋变故障", "过流", "过压", "12V/24V异常",
        "欠压", "功率过载", "控制器过温", "电机过温"};
    return (f >= 0 && f < FAULT_COUNT) ? d[f] : "未知";
}

// ─────────────────────────── CAN 层写入 ───────────────────────────
void CarState::onMcuStatus(int motor, const McuStatus &s) {
    double t = nowSec();
    std::lock_guard<std::mutex> lk(mtx_);
    if (motor < 1 || motor > 4) return;
    MotorState &m = motors_[motor - 1];
    m.valid = true;
    m.speed_rpm = s.speed_rpm;
    m.torque_permil = s.torque_permil;
    m.mode = s.mode;
    m.mcu_ready = s.mcu_ready;
    m.precharge = s.precharge;
    m.selfcheck = s.selfcheck;
    m.error_level = s.error_level;
    m.faults = s.faults;
    m.t_vcu1 = t;
    m.t_last = t;
    if (t > last_any_t_) last_any_t_ = t;
    logFrameLocked("MCU2VCU1", motor, &s, nullptr);
}

void CarState::onMayaFrame(uint32_t id, const uint8_t *data) {
    const double t = nowSec();
    std::lock_guard<std::mutex> lk(mtx_);
    if (id == 0x200110) {
        maya_.rpm = data[0] | (data[1] << 8);
        maya_.voltage = data[2] * 4.0;
        maya_.inverter_temp = static_cast<int>(data[3]) - 40;
        maya_.power = data[4];
        maya_.dtc1 = data[6];
        maya_.dtc2 = data[7];
        maya_.feedback_time = t;
        MotorState &m = motors_[0];
        m.valid = true;
        m.speed_rpm = maya_.rpm;
        m.t_last = t;
    } else if (id == 0x1000F0) {
        maya_.motor_temp = std::max(static_cast<int>(data[3]),
            std::max(static_cast<int>(data[4]), static_cast<int>(data[5]))) - 40;
        maya_.temperature_time = t;
    }
    if (t > last_any_t_) last_any_t_ = t;
}

void CarState::onMotorSpeed(int motor, double rpm) {
    if (motor < 1 || motor > 4) return;
    double t = nowSec();
    std::lock_guard<std::mutex> lk(mtx_);
    MotorState &m = motors_[motor - 1];
    m.valid = true;
    m.speed_rpm = rpm;
    m.t_last = t;
    if (t > last_any_t_) last_any_t_ = t;
}

void CarState::onMcuAnalog(int motor, const McuAnalog &a) {
    double t = nowSec();
    std::lock_guard<std::mutex> lk(mtx_);
    if (motor < 1 || motor > 4) return;
    MotorState &m = motors_[motor - 1];
    m.valid = true;
    m.mcu_temp = a.mcu_temp;
    m.motor_temp = a.motor_temp;
    m.voltage = a.voltage;
    m.dc_current = a.dc_current;
    m.ac_current = a.ac_current;
    m.t_vcu2 = t;
    m.t_last = t;
    if (t > last_any_t_) last_any_t_ = t;
    // 能量积分: 功率 = V×I (kW), 交给 EnergyManager (算法预留)
    // 注意: 单电机报文。四电机车需分别积分累加 (TODO)。
    energy_.onPowerKw(a.voltage * a.dc_current / 1000.0);
    logFrameLocked("MCU2VCU2", motor, nullptr, &a);
}

void CarState::onFrameRx() {
    rx_total_.fetch_add(1);
    double t = nowSec();
    double dt = t - rate_t0_;
    if (dt >= 1.0) {
        rx_rate_.store(rx_n_ / dt);
        rx_n_ = 0;
        rate_t0_ = t;
    }
    rx_n_++;
}

void CarState::onBms(const BmsStatus &b) {
    std::lock_guard<std::mutex> lk(mtx_);
    soc_ = b.soc;
    soh_ = b.soh;
    pack_v_ = b.pack_voltage;
    pack_i_ = b.pack_current;
    bms_temp_ = b.max_temp;
    bms_faults_ = b.faults;
    energy_.setSoc(b.soc);   // 能量推荐用当前 SOC
    double t = nowSec();
    if (t > last_any_t_) last_any_t_ = t;
}

// ─────────────── 科列 BMS 真实协议 ──────────────────────────
void CarState::onBmsInfo(const BmsInfo &b) {
    std::lock_guard<std::mutex> lk(mtx_);
    soc_ = b.soc;
    soh_ = b.soh;
    pack_v_ = b.voltage;
    pack_i_ = b.current;
    bms_state_ = b.state;
    bms_alarm_level_ = b.alarm_level;
    bms_life_ = b.life;
    energy_.setSoc(b.soc);   // 能量推荐用当前 SOC (真实 BMS)
    double t = nowSec();
    const double kw = b.voltage * b.current / 1000.0;
    const double dt = t - bms_last_t_;
    // Integrate only consecutive fresh BMS samples. Missing intervals do not count as zero power.
    if (bms_last_t_ > 0 && dt > 0 && dt < 1.0) {
        battery_kw_seconds_ += (previous_battery_kw_ + kw) * 0.5 * dt;
        battery_sample_seconds_ += dt;
    }
    previous_battery_kw_ = kw;
    bms_last_t_ = t;
    if (t > last_any_t_) last_any_t_ = t;
}

void CarState::onBmsMaxV(const BmsMaxV &b) {
    std::lock_guard<std::mutex> lk(mtx_);
    cell_v_max_ = b.max_cell_mv;
    cell_v_min_ = b.min_cell_mv;
    cell_v_max_no_ = b.max_cell_no;
    cell_v_min_no_ = b.min_cell_no;
    double t = nowSec();
    bms_voltage_time_ = t;
    if (t > last_any_t_) last_any_t_ = t;
}

void CarState::onBmsMaxT(const BmsMaxT &b) {
    std::lock_guard<std::mutex> lk(mtx_);
    bms_temp_ = b.max_temp;
    bms_min_temp_ = b.min_temp;
    cell_t_max_no_ = b.max_temp_no;
    cell_t_min_no_ = b.min_temp_no;
    bms_cooling_ = b.cooling;
    bms_heating_ = b.heating;
    double t = nowSec();
    bms_temperature_time_ = t;
    if (t > last_any_t_) last_any_t_ = t;
}

void CarState::onBmsRelay(const BmsRelay &b) {
    std::lock_guard<std::mutex> lk(mtx_);
    bms_pos_rly_ = b.pos == 1;      // 1=闭合
    bms_neg_rly_ = b.neg == 1;
    bms_pre_rly_ = b.pre == 1;
    bms_chr_state_ = b.chr_state;
    double t = nowSec();
    if (t > last_any_t_) last_any_t_ = t;
}

void CarState::onBmsPower(const BmsPower &b) {
    std::lock_guard<std::mutex> lk(mtx_);
    bms_max_chr_curt_ = b.max_chr_curt;
    bms_max_dis_curt_ = b.max_dis_curt;
    bms_max_chr_pwr_ = b.max_chr_pwr;
    bms_max_dis_pwr_ = b.max_dis_pwr;
    double t = nowSec();
    if (t > last_any_t_) last_any_t_ = t;
}

void CarState::onBmsAlarm(const BmsAlarm &b) {
    std::lock_guard<std::mutex> lk(mtx_);
    bms_alarm_ = b;
    if (b.max_level > bms_alarm_level_) bms_alarm_level_ = b.max_level;
    double t = nowSec();
    bms_alarm_time_ = t;
    if (t > last_any_t_) last_any_t_ = t;
}

void CarState::onBmsCellV(const BmsCellV &b) {
    std::lock_guard<std::mutex> lk(mtx_);
    (void)b;   // 单体电压帧高频, 仅保持心跳 (细节由 MAXV 汇总)
    double t = nowSec();
    if (t > last_any_t_) last_any_t_ = t;
}

void CarState::onBmsCellT(const BmsCellT &b) {
    std::lock_guard<std::mutex> lk(mtx_);
    (void)b;   // 单体温度帧高频, 仅保持心跳 (细节由 MAXT 汇总)
    double t = nowSec();
    if (t > last_any_t_) last_any_t_ = t;
}

void CarState::onVcuDash(const VcuDash &d) {
    std::lock_guard<std::mutex> lk(mtx_);
    bspd_ = d.bspd;
    brake_ = d.brake_pressure;
    s1_ = d.sector1;
    s2_ = d.sector2;
    // brake_active 无独立显示字段, 制动压力本身即表示
    double t = nowSec();
    if (t > last_any_t_) last_any_t_ = t;
}

// ─────────────────────────── 快照 ───────────────────────────
void CarState::fillSnapshotLocked(CarSnapshot &snap) const {
    double now = nowSec();
    snap.maya = maya_;
    snap.power_sample_seconds = battery_sample_seconds_;
    snap.average_battery_kw = battery_sample_seconds_ > 0
        ? battery_kw_seconds_ / battery_sample_seconds_ : 0.0;
    snap.bms_voltage_live = bms_voltage_time_ >= 0 && now - bms_voltage_time_ < 2.0;
    snap.bms_temperature_live = bms_temperature_time_ >= 0 && now - bms_temperature_time_ < 2.0;
    snap.bms_alarm_live = bms_alarm_time_ >= 0 && now - bms_alarm_time_ < 2.0;
    snap.maya.feedback_live = maya_.feedback_time >= 0 && now - maya_.feedback_time < 1.0;
    snap.maya.temperature_live = maya_.temperature_time >= 0 && now - maya_.temperature_time < 1.0;

    // 选择当前电机: 固定 / 自动(最新活跃)
    int idx = -1;
    if (active_motor_ >= 1 && active_motor_ <= 4) {
        if (motors_[active_motor_ - 1].valid) idx = active_motor_ - 1;
    } else {
        double newest = -1.0;
        for (int i = 0; i < 4; ++i) {
            if (motors_[i].valid && motors_[i].t_last > newest) {
                newest = motors_[i].t_last;
                idx = i;
            }
        }
    }
    if (idx < 0) idx = 0;   // 无数据时退回电机 1 默认值

    const MotorState &m = motors_[idx];
    snap.active_motor = idx + 1;
    snap.speed_rpm = m.speed_rpm;
    snap.speed_kmh = std::max(0.0, m.speed_rpm * kmh_per_rpm_);
    snap.torq = m.torque_permil;
    snap.mcu_temp = m.mcu_temp;
    snap.mtr_temp = m.motor_temp;
    snap.vdc = m.voltage;
    snap.idc = m.dc_current;
    snap.mcu_rdy = m.mcu_ready;
    snap.prchg = m.precharge;
    snap.error_level = m.error_level;
    snap.mode = m.mode;

    // 故障位 → 结构化数组 + 渲染用 bool 字段
    snap.faults = m.faults;
    snap.frs = m.faults[FRS]; snap.foc = m.faults[FOC]; snap.fov = m.faults[FOV];
    snap.fuv = m.faults[FUV]; snap.fop = m.faults[FOP];
    snap.fmt = m.faults[FMT]; snap.fit = m.faults[FIT];
    snap.fbspd = bspd_;   // BSPD 独立来源

    // 派生告警等级 + HV READY (任何故障位都视为不安全)
    bool any_fault = false;
    for (bool f : m.faults) any_fault |= f;
    any_fault |= bspd_;
    snap.alarm_level = std::max(m.error_level, any_fault ? 1 : 0);
    snap.hv_ready = m.mcu_ready && m.precharge && m.error_level == 0 && !any_fault;

    // 新鲜度
    snap.vcu1_age = (m.t_vcu1 > 0) ? now - m.t_vcu1 : -1.0;
    snap.vcu2_age = (m.t_vcu2 > 0) ? now - m.t_vcu2 : -1.0;
    snap.data_alive = (last_any_t_ > 0) && (now - last_any_t_) < 1.0;
    snap.motor_count = 0;
    for (const auto &mm : motors_) if (mm.valid) snap.motor_count++;

    // 辅助量 / 统计
    snap.soc = soc_;
    snap.soh = soh_;
    snap.pack_voltage = pack_v_;
    snap.pack_current = pack_i_;
    snap.bms_max_temp = bms_temp_;
    snap.bms_faults = bms_faults_;
    // ── 科列 BMS 真实协议 ──
    snap.bms_state = bms_state_;
    snap.bms_alarm_level = bms_alarm_level_;
    snap.bms_life = bms_life_;
    snap.bms_min_temp = bms_min_temp_;
    snap.cell_v_max = cell_v_max_;
    snap.cell_v_min = cell_v_min_;
    snap.cell_v_max_no = cell_v_max_no_;
    snap.cell_v_min_no = cell_v_min_no_;
    snap.cell_t_max_no = cell_t_max_no_;
    snap.cell_t_min_no = cell_t_min_no_;
    snap.bms_max_chr_curt = bms_max_chr_curt_;
    snap.bms_max_dis_curt = bms_max_dis_curt_;
    snap.bms_max_chr_pwr = bms_max_chr_pwr_;
    snap.bms_max_dis_pwr = bms_max_dis_pwr_;
    snap.bms_pos_rly = bms_pos_rly_;
    snap.bms_neg_rly = bms_neg_rly_;
    snap.bms_pre_rly = bms_pre_rly_;
    snap.bms_chr_state = bms_chr_state_;
    snap.bms_cooling = bms_cooling_;
    snap.bms_heating = bms_heating_;
    snap.bms_alarm = bms_alarm_;
    snap.bms_age = (bms_last_t_ > 0) ? now - bms_last_t_ : -1.0;
    snap.bms_alive = (bms_last_t_ > 0) && (now - bms_last_t_) < 1.0;
    snap.lap = lap_;
    snap.gx = gx_;
    snap.gy = gy_;
    snap.brake_pressure = brake_;
    snap.sector1 = s1_; snap.sector2 = s2_; snap.sector3 = s3_;
    snap.s1_ok = s1ok_; snap.s2_ok = s2ok_; snap.s3_ok = s3ok_;
    snap.rx_total = rx_total_.load();
    snap.rx_rate = rx_rate_.load();
    snap.energy = energy_.info();   // 能量推荐快照
}

void CarState::notifyLapComplete() {
    std::lock_guard<std::mutex> lk(mtx_);
    energy_.onLapComplete();
}

CarSnapshot CarState::snapshot() const {
    std::lock_guard<std::mutex> lk(mtx_);
    CarSnapshot snap;
    fillSnapshotLocked(snap);
    return snap;
}

bool CarState::dataAlive(double window) const {
    double t = nowSec();
    std::lock_guard<std::mutex> lk(mtx_);
    return last_any_t_ > 0 && (t - last_any_t_) < window;
}

// ─────────────────────────── 配置 ───────────────────────────
void CarState::setSoc(double s) {
    std::lock_guard<std::mutex> lk(mtx_);
    soc_ = s;
}
void CarState::setAux(double lap, double gx, double gy) {
    std::lock_guard<std::mutex> lk(mtx_);
    lap_ = lap;
    gx_ = gx;
    gy_ = gy;
}
void CarState::setBrake(double bar) {
    std::lock_guard<std::mutex> lk(mtx_);
    brake_ = bar;
}
void CarState::setSectors(double s1, double s2, double s3,
                          bool ok1, bool ok2, bool ok3) {
    std::lock_guard<std::mutex> lk(mtx_);
    s1_ = s1; s2_ = s2; s3_ = s3;
    s1ok_ = ok1; s2ok_ = ok2; s3ok_ = ok3;
}
void CarState::setBspdFault(bool on) {
    std::lock_guard<std::mutex> lk(mtx_);
    bspd_ = on;
}

// ─────────────────────────── 数据记录 ───────────────────────────
bool CarState::openLog(const std::string &path) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (logf_) { std::fclose(logf_); logf_ = nullptr; }
    logf_ = std::fopen(path.c_str(), "a");
    if (!logf_) return false;
    if (std::ftell(logf_) == 0) {   // 空文件写表头
        std::fprintf(logf_, "t_mot,wall,motor,msg,speed_rpm,torque_permil,mode,"
                            "ready,precharge,error_level,fault_bits,"
                            "mcu_temp,motor_temp,voltage,dc_current,ac_current\n");
        std::fflush(logf_);
    }
    return true;
}

void CarState::closeLog() {
    std::lock_guard<std::mutex> lk(mtx_);
    if (logf_) { std::fflush(logf_); std::fclose(logf_); logf_ = nullptr; }
}

void CarState::logFrameLocked(const char *name, int motor,
                              const McuStatus *s, const McuAnalog *a) {
    if (!logf_) return;
    std::time_t wall = std::time(nullptr);
    std::tm tmv;
    ::localtime_r(&wall, &tmv);
    char wall_s[32];
    std::strftime(wall_s, sizeof(wall_s), "%H:%M:%S", &tmv);
    std::fprintf(logf_, "%.3f,%s,%d,%s",
                 nowSec(), wall_s, motor, name);
    if (s) {
        unsigned bits = 0;
        for (int i = 0; i < FAULT_COUNT; ++i) if (s->faults[i]) bits |= 1u << i;
        std::fprintf(logf_, ",%.1f,%d,%d,%d,%d,%d,0x%02X,"
                            ",,,",
                     s->speed_rpm, s->torque_permil, s->mode,
                     s->mcu_ready ? 1 : 0, s->precharge ? 1 : 0,
                     s->error_level, bits);
    } else if (a) {
        std::fprintf(logf_, ",,,,,,,,%.1f,%.1f,%.1f,%.1f,%.1f",
                     a->mcu_temp, a->motor_temp, a->voltage,
                     a->dc_current, a->ac_current);
    }
    std::fprintf(logf_, "\n");
    std::fflush(logf_);
}

} // namespace fsc
