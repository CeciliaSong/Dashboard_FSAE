// FS Dashboard — CarState 中间层单元测试 (无硬件)
// =================================================
// 覆盖: 数据聚合 / 电机仲裁 / 派生计算 / HV READY / 故障映射 /
//       新鲜度 / 数据记录 / 能量推荐预留 (EnergyManager)
// 运行: make test  (或 g++ -std=c++17 -O2 -o car_state_test car_state_test.cpp
//                        car_state.cpp can_protocol.cpp energy.cpp && ./car_state_test)
#include "car_state.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

static int g_fails = 0;

static void check(const char *label, bool ok, const char *detail = "") {
    if (!ok) { ++g_fails; std::printf("  ✗ %s %s\n", label, detail); }
    else     { std::printf("  ✓ %s\n", label); }
}
static void checkD(const char *label, double got, double want) {
    char buf[128];
    std::snprintf(buf, sizeof(buf), "(got %.4f, want %.4f)", got, want);
    check(label, std::fabs(got - want) < 1e-6, buf);
}
static void checkI(const char *label, int got, int want) {
    char buf[128];
    std::snprintf(buf, sizeof(buf), "(got %d, want %d)", got, want);
    check(label, got == want, buf);
}

static fsc::McuStatus mkStatus(int motor, double rpm, int torque, int error_lv,
                               bool ready, bool prchg, bool oc = false) {
    fsc::McuStatus s;
    s.motor = motor;
    s.speed_rpm = rpm;
    s.torque_permil = torque;
    s.mode = 1;
    s.mcu_ready = ready;
    s.precharge = prchg;
    s.selfcheck = true;
    s.error_level = error_lv;
    s.faults[fsc::FOC] = oc;
    return s;
}

static fsc::McuAnalog mkAnalog(int motor, double mt, double v, double dc) {
    fsc::McuAnalog a;
    a.motor = motor;
    a.mcu_temp = mt;
    a.motor_temp = mt - 10.0;
    a.voltage = v;
    a.dc_current = dc;
    a.ac_current = dc * 0.9;
    return a;
}

int main() {
    std::printf("CarState 中间层自测:\n");

    // ── 1. 聚合 + 自动仲裁: M1 先到, M2 后到 → 显示 M2 ──
    {
        fsc::CarState cs;
        cs.onMcuStatus(1, mkStatus(1, 1000, 300, 0, true, true));
        cs.onMcuAnalog(1, mkAnalog(1, 40, 355, 12));
        cs.onMcuStatus(2, mkStatus(2, 2000, 500, 0, true, true));
        cs.onMcuAnalog(2, mkAnalog(2, 45, 340, 30));
        auto snap = cs.snapshot();
        checkI("自动仲裁选中 M2", snap.active_motor, 2);
        checkD("speed_rpm=M2", snap.speed_rpm, 2000.0);
        checkD("speed_kmh (2000×0.012)", snap.speed_kmh, 24.0);
        checkD("torq=M2", snap.torq, 500.0);
        checkD("vdc=M2", snap.vdc, 340.0);
        checkD("mtr_temp=M2", snap.mtr_temp, 35.0);   // 40-10
        checkI("motor_count", snap.motor_count, 2);
        check("data_alive=true", snap.data_alive);
        check("vcu1_age>=0", snap.vcu1_age >= 0.0);
        check("vcu2_age>=0", snap.vcu2_age >= 0.0);
    }

    // ── 2. 固定电机: 锁 M1, M2 帧忽略 ──
    {
        fsc::CarState cs;
        cs.setActiveMotor(1);
        cs.onMcuStatus(1, mkStatus(1, 1000, 300, 0, true, true));
        cs.onMcuStatus(2, mkStatus(2, 9000, 900, 3, false, false));
        auto snap = cs.snapshot();
        checkI("固定 M1", snap.active_motor, 1);
        checkD("speed=M1", snap.speed_rpm, 1000.0);
    }

    // ── 3. 派生: HV READY + kW + 故障映射 ──
    {
        fsc::CarState cs;
        cs.onMcuStatus(1, mkStatus(1, 5000, 600, 0, true, true, /*oc*/ true));
        cs.onMcuAnalog(1, mkAnalog(1, 50, 355, 12.3));
        auto snap = cs.snapshot();
        check("faults[FOC]=true", snap.faults[fsc::FOC]);
        check("foc bool 同步", snap.foc);
        check("fov bool 同步 false", !snap.fov);
        checkD("power_kw 由渲染层算 (此处仅验字段)", snap.vdc, 355.0);
        check("hv_ready=false (有故障位)", !snap.hv_ready);
        checkI("alarm_level=1 (派生)", snap.alarm_level, 1);
    }
    {
        fsc::CarState cs;
        cs.onMcuStatus(1, mkStatus(1, 5000, 600, 0, true, true));
        auto snap = cs.snapshot();
        check("hv_ready=true (无故障)", snap.hv_ready);
        cs.onMcuStatus(1, mkStatus(1, 5000, 600, 2, true, true));
        snap = cs.snapshot();
        check("hv_ready=false (error_level>0)", !snap.hv_ready);
        checkI("error_level", snap.error_level, 2);
    }

    // ── 4. 新鲜度: 无数据 → data_alive=false, 各 age=-1 ──
    {
        fsc::CarState cs;
        auto snap = cs.snapshot();
        check("无数据 data_alive=false", !snap.data_alive);
        checkD("无数据 vcu1_age=-1", snap.vcu1_age, -1.0);
        checkD("无数据 vcu2_age=-1", snap.vcu2_age, -1.0);
        checkI("无数据 motor_count=0", snap.motor_count, 0);
        check("无数据 dataAlive()=false", !cs.dataAlive());
    }

    // ── 5. 数据记录 ──
    {
        fsc::CarState cs;
        const char *path = "/tmp/fs_dash_carstate_test.csv";
        std::remove(path);
        check("openLog", cs.openLog(path));
        cs.onMcuStatus(1, mkStatus(1, 1234, 500, 1, true, true, true));
        cs.onMcuAnalog(1, mkAnalog(1, 50, 355, 12.3));
        cs.closeLog();
        FILE *f = std::fopen(path, "r");
        check("日志文件存在", f != nullptr);
        if (f) {
            char line[512];
            std::fgets(line, sizeof(line), f);   // 表头
            check("表头含 msg", std::strstr(line, "msg") != nullptr);
            std::fgets(line, sizeof(line), f);   // MCU2VCU1
            check("第1行 MCU2VCU1", std::strstr(line, "MCU2VCU1") != nullptr);
            check("第1行含转速", std::strstr(line, "1234.0") != nullptr);
            std::fgets(line, sizeof(line), f);   // MCU2VCU2
            check("第2行 MCU2VCU2", std::strstr(line, "MCU2VCU2") != nullptr);
            check("第2行含电压", std::strstr(line, "355.0") != nullptr);
            std::fclose(f);
        }
        std::remove(path);
    }

    // ── 6. 故障诊断描述 ──
    {
        check("faultName(FOC)", std::strcmp(fsc::faultName(fsc::FOC), "OC") == 0);
        check("faultDesc(FIT)", std::strcmp(fsc::faultDesc(fsc::FIT), "电机过温") == 0);
    }

    // ── 7. v23 辅助量: BRAKE / SECTORS / BSPD ──
    {
        fsc::CarState cs;
        cs.onMcuStatus(1, mkStatus(1, 1000, 300, 0, true, true));
        cs.setBrake(35.5);
        cs.setSectors(10.1, 11.2, 12.3, true, false, true);
        cs.setBspdFault(true);
        auto snap = cs.snapshot();
        checkD("brake_pressure", snap.brake_pressure, 35.5);
        checkD("sector1", snap.sector1, 10.1);
        checkD("sector3", snap.sector3, 12.3);
        check("s2_ok=false", !snap.s2_ok);
        check("s3_ok=true", snap.s3_ok);
        check("fbspd=true", snap.fbspd);
        check("hv_ready=false (BSPD)", !snap.hv_ready);
        checkI("alarm_level=1 (BSPD)", snap.alarm_level, 1);
        cs.setBspdFault(false);
        snap = cs.snapshot();
        check("fbspd=false", !snap.fbspd);
        check("hv_ready=true (BSPD 清除)", snap.hv_ready);
    }

    // ── 8. BMS2VCU / VCU2DASH (测试平台) ──
    {
        fsc::CarState cs;
        cs.onMcuStatus(1, mkStatus(1, 1000, 300, 0, true, true));
        fsc::BmsStatus b;
        b.soc = 42; b.soh = 90;
        b.pack_voltage = 340.0; b.pack_current = -15.5; b.max_temp = 48.0;
        b.faults = 0x02;   // 欠压
        cs.onBms(b);
        fsc::VcuDash vd;
        vd.bspd = true;
        vd.brake_pressure = 28.5;
        vd.sector1 = 15.25; vd.sector2 = 16.5;
        cs.onVcuDash(vd);
        auto snap = cs.snapshot();
        checkD("soc (BMS)", snap.soc, 42.0);
        checkI("soh (BMS)", snap.soh, 90);
        checkD("pack_voltage (BMS)", snap.pack_voltage, 340.0);
        checkD("pack_current (BMS)", snap.pack_current, -15.5);
        checkD("bms_max_temp", snap.bms_max_temp, 48.0);
        checkI("bms_faults", snap.bms_faults, 0x02);
        check("fbspd (VCU2DASH)", snap.fbspd);
        checkD("brake (VCU2DASH)", snap.brake_pressure, 28.5);
        checkD("sector1 (VCU2DASH)", snap.sector1, 15.25);
        checkD("sector2 (VCU2DASH)", snap.sector2, 16.5);
        check("hv_ready=false (BSPD)", !snap.hv_ready);
        // BMS 报文也计入新鲜度
        check("data_alive=true (BMS/VCU2DASH)", snap.data_alive);
    }

    // ── 9. 能量推荐预留 (EnergyManager) ──
    {
        fsc::EnergyManager em;
        // 首次 onPowerKw 只设基准, 不积分
        em.onPowerKw(50.0, 0.0);
        // 模拟: 35.5kW 持续 60s → 35.5*60/3600 = 0.5917 kWh
        em.onPowerKw(35.5, 60.0);
        auto ei = em.info();
        check("能量 active", ei.active);
        checkD("积分 35.5kW×60s", ei.lap_kwh, 0.5916666667);
        checkD("total_kwh", ei.total_kwh, 0.5916666667);

        // 配置赛道 22 圈, SOC 90%, 6kWh → 推荐每圈
        em.setTotalLaps(22);
        em.setSoc(90.0);
        em.setBatteryKwh(6.0);
        em.setSafety(0.9);
        ei = em.info();
        double wantRec = (0.9 * 6.0 * 0.90 - 0.5916666667) / 22.0;
        checkD("推荐每圈能耗 (占位算法)", ei.rec_kwh, wantRec);
        checkI("total_laps", ei.total_laps, 22);
        checkD("lap_pct", ei.lap_pct, 0.5916666667 / wantRec * 100.0);

        // 按圈结算
        em.onLapComplete();
        ei = em.info();
        checkI("laps_done=1", ei.laps_done, 1);
        checkD("last_lap_kwh", ei.last_lap_kwh, 0.5916666667);
        checkD("本圈清零 (lap_kwh=0)", ei.lap_kwh, 0.0);
        // 第二圈再耗
        em.onPowerKw(20.0, 30.0);   // 20kW×30s = 0.1667 kWh
        ei = em.info();
        checkD("第二圈积分", ei.lap_kwh, 0.1666666667);
        check("soc_proj 合理 (0~100)", ei.soc_proj >= 0 && ei.soc_proj <= 100);
    }

    // ── 10. CarState 透传能量 ──
    {
        fsc::CarState cs;
        cs.setTrackTotalLaps(22);
        cs.setBatteryKwh(6.0);
        cs.onMcuAnalog(1, mkAnalog(1, 50, 355, 100));   // 35.5kW
        auto snap = cs.snapshot();
        check("snapshot 含 energy", snap.energy.active ||
              snap.energy.total_laps == 22);
        checkI("snapshot energy.total_laps", snap.energy.total_laps, 22);
        cs.notifyLapComplete();
        snap = cs.snapshot();
        checkI("notifyLapComplete → laps_done", snap.energy.laps_done, 1);
    }

    std::printf("\n%s\n", g_fails == 0 ? "全部通过 ✅" : "有失败 ❌");
    return g_fails == 0 ? 0 : 1;
}
