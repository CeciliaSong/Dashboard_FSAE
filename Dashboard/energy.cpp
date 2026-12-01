// FS Dashboard — EnergyManager 实现
#include "energy.h"

#include <algorithm>
#include <ctime>

namespace fsc {

double EnergyManager::nowSec() {
    struct timespec ts;
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

void EnergyManager::onPowerKw(double kw, double dtSec) {
    double t = nowSec();
    if (dtSec < 0) {
        if (last_t_ < 0) { last_t_ = t; return; }   // 第一次调用只设基准
        dtSec = t - last_t_;
        last_t_ = t;
        if (dtSec < 0) dtSec = 0;
    }
    // 只累计放电能耗 (kw>0)。回充(负功率)不计消耗, 按需可改成净能耗 max(0,kw) 或 abs
    double power = std::max(0.0, kw);
    lap_kwh_ += power * dtSec / 3600.0;              // kW × h
    if (lap_kwh_ > 1e-4) active_ = true;
}

void EnergyManager::onLapComplete() {
    laps_done_++;
    last_lap_kwh_ = lap_kwh_;
    total_kwh_ += lap_kwh_;
    lap_kwh_ = 0;                                    // 新一圈从 0 开始
    if (total_kwh_ > 1e-4 || total_laps_ > 0) active_ = true;
}

void EnergyManager::reset() {
    soc_ = 100.0;
    total_laps_ = 0;
    laps_done_ = 0;
    lap_kwh_ = 0;
    total_kwh_ = 0;
    last_lap_kwh_ = 0;
    last_t_ = -1.0;
    active_ = false;
}

// ⚠️ 占位推荐算法 — TODO: 替换为真正的能量推荐算法
//   当前: 剩余可用能量 / 剩余圈数 (线性分配, 带安全系数)
//   已耗 = 已结算圈 + 当前进行中的圈
double EnergyManager::recommendKwh() const {
    if (total_laps_ <= 0) return 0;
    int remain = total_laps_ - laps_done_;
    if (remain <= 0) return 0;
    double usable = soc_ / 100.0 * battery_kwh_ * safety_;   // 剩余可用 (kWh)
    double spent = total_kwh_ + lap_kwh_;                     // 已耗 (含当前圈)
    double left = usable - spent;
    if (left <= 0) return 0;
    return left / remain;
}

EnergyInfo EnergyManager::info() const {
    EnergyInfo i;
    i.active = active_;
    i.lap_kwh = lap_kwh_;
    i.last_lap_kwh = last_lap_kwh_;
    i.total_kwh = total_kwh_ + lap_kwh_;   // 总能耗 = 已结算 + 当前圈
    i.rec_kwh = recommendKwh();
    i.laps_done = laps_done_;
    i.total_laps = total_laps_;
    if (i.rec_kwh > 0) i.lap_pct = lap_kwh_ / i.rec_kwh * 100.0;
    // 预测完赛剩余 SOC: 用"已耗平均每圈能耗"推算剩余圈消耗
    if (total_laps_ > 0 && laps_done_ > 0 && battery_kwh_ > 0) {
        double remain = total_laps_ - laps_done_;
        double avg = total_kwh_ / laps_done_;
        double need = avg * remain;
        i.soc_proj = soc_ - need / battery_kwh_ * 100.0;
        i.soc_proj = std::max(0.0, std::min(100.0, i.soc_proj));
    } else {
        i.soc_proj = soc_;
    }
    return i;
}

} // namespace fsc
