// FS Dashboard — 能量推荐算法预留框架 (Energy Manager)
// =====================================================
// 负责: 功率积分 → 按圈结算能耗 → 输出"能量推荐"给仪表盘能耗条。
//
//  ⚠️ 这是【预留框架】: 接口与数据流已就绪, 推荐算法当前为
//     "剩余可用能量 / 剩余圈数"的线性占位实现。
//     TODO: 替换 recommendKwh() 为真正的能量推荐算法
//     (SOC 放电曲线 / 圈速模型 / 每圈能耗历史 / 天气风阻 / 电池温度降额...)
//
//  数据流:
//     onPowerKw()  (来自 MCU2VCU2 的 V×I, 由 CarState 调用)
//          │  按时间积分
//     onLapComplete()  (圈计时器每过线调用)
//          │  按圈结算 → 每圈能耗 / 累计能耗
//     setSoc() / setTotalLaps() / setBatteryKwh()
//          │
//     info()  →  本圈能耗 / 推荐每圈能耗 / 预测完赛SOC / 能耗进度
//
//  使用:
//     EnergyManager e;
//     e.setTotalLaps(22); e.setBatteryKwh(6.0); e.setSafety(0.9);
//     e.onPowerKw(vdc*idc/1000);          // 每帧
//     ... 每圈: e.onLapComplete();
//     auto info = e.info();               // 显示层读
#pragma once

namespace fsc {

// 能量信息快照 (显示层只读)
struct EnergyInfo {
    bool   active = false;    // 是否有能量数据 (功率累计>阈值 或 已配置赛道)
    double lap_kwh = 0;       // 本圈已耗能量 (kWh)
    double last_lap_kwh = 0;  // 上一圈能耗 (kWh)
    double total_kwh = 0;     // 累计能耗 (kWh)
    double rec_kwh = 0;       // ★ 推荐每圈能耗 (kWh) — 能量推荐核心输出
    double lap_pct = 0;       // 本圈能耗 / 推荐 (0~100+, 超100=超支变红)
    double soc_proj = 0;      // 按当前节奏预测完赛剩余 SOC (%)
    int    laps_done = 0;     // 已完成圈数
    int    total_laps = 0;    // 赛道总圈数 (0 = 未配置)
};

// 能量推荐管理器
class EnergyManager {
public:
    EnergyManager() = default;

    // ── 输入 ──────────────────────────────────────────────
    // 每帧功率 (kW, 正=放电)。dtSec<0 时用内部单调时钟自动算间隔 (真机)。
    // 测试/回放可显式传 dtSec 模拟时间。
    void onPowerKw(double kw, double dtSec = -1.0);

    // 每圈完成时结算 (由圈计时器/外部调用)
    void onLapComplete();

    // 配置
    void setSoc(double socPct) { soc_ = socPct; }          // 来自 BMS
    void setTotalLaps(int n)    { total_laps_ = n > 0 ? n : 0; active_ = true; }
    void setBatteryKwh(double k){ battery_kwh_ = k > 0 ? k : 0; }
    void setSafety(double s)    { safety_ = s; }           // 安全系数 0~1
    void reset();

    // ── 输出 ──────────────────────────────────────────────
    EnergyInfo info() const;

private:
    // ⚠️ 占位推荐算法: 剩余可用能量 / 剩余圈数 (线性分配)
    // TODO: 替换为真正的能量推荐算法
    double recommendKwh() const;
    static double nowSec();

    double soc_ = 100.0;
    double battery_kwh_ = 6.0;    // 默认 6 kWh (FSAE 常见容量), 按实际电池配置
    double safety_ = 0.90;
    int    total_laps_ = 0;
    int    laps_done_ = 0;
    double lap_kwh_ = 0;          // 本圈累计
    double total_kwh_ = 0;
    double last_lap_kwh_ = 0;
    double last_t_ = -1.0;        // 上次积分时刻
    bool   active_ = false;
};

} // namespace fsc
