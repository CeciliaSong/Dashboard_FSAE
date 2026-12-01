// FS Dashboard — CAN 报文模拟器 (C++ / SocketCAN)
// =================================================
// 按真实 DBC 编码周期发送 MCU2VCU1 / MCU2VCU2, 用于无整车时验证解析链路。
// 与 can_sim.py 行为一致; 配合回环 (CAN0_H<->CAN1_H, CAN0_L<->CAN1_L, GND<->GND):
//   终端1: ./can_sim --channel can0 --motor 1 [--faults]
//   终端2: ./dashboard --can --channel can0
// 编译: make can_sim
#include "can_protocol.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>

#include <sys/ioctl.h>
#include <sys/socket.h>
#include <net/if.h>
#include <unistd.h>
#include <linux/can.h>
#include <linux/can/raw.h>

static double nowSec() {
    struct timespec ts;
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static void usage(const char *argv0) {
    std::printf(
        "FS Dashboard CAN 模拟器 (按 DBC 编码发包)\n"
        "用法: %s [--channel can0] [--motor 1..4] [--rate 20] [--faults]\n"
        "  --faults  周期性注入过流/欠压故障 (验证报警显示)\n",
        argv0);
}

int main(int argc, char **argv) { return 1;
    std::string channel = "can0";
    int motor = 1;
    double rate = 20.0;
    bool inject_faults = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--channel" && i + 1 < argc) channel = argv[++i];
        else if (a == "--motor" && i + 1 < argc) motor = atoi(argv[++i]);
        else if (a == "--rate" && i + 1 < argc) rate = atof(argv[++i]);
        else if (a == "--faults") inject_faults = true;
        else if (a == "--help" || a == "-h") { usage(argv[0]); return 0; }
        else { std::fprintf(stderr, "未知参数: %s\n", a.c_str()); return 1; }
    }
    if (motor < 1 || motor > 4) { std::fprintf(stderr, "--motor 需为 1~4\n"); return 1; }

    int sock = ::socket(PF_CAN, SOCK_RAW, CAN_RAW);
    if (sock < 0) { std::perror("socket"); return 1; }
    struct ifreq ifr;
    std::memset(&ifr, 0, sizeof(ifr));
    std::strncpy(ifr.ifr_name, channel.c_str(), IFNAMSIZ - 1);
    if (::ioctl(sock, SIOCGIFINDEX, &ifr) < 0) {
        std::perror("ioctl(SIOCGIFINDEX)");
        std::fprintf(stderr, "接口 %s 不存在, 先执行: sudo ip link set %s up ...\n",
                     channel.c_str(), channel.c_str());
        return 1;
    }
    struct sockaddr_can addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.can_family = AF_CAN;
    addr.can_ifindex = ifr.ifr_ifindex;
    if (::bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        std::perror("bind"); return 1;
    }

    std::printf("[SIM] 通道=%s 电机=M%d 频率=%.0fHz 故障注入=%s\n",
                channel.c_str(), motor, rate,
                inject_faults ? "开" : "关");
    std::printf("[SIM] Ctrl+C 退出\n");

    const double dt = 1.0 / rate;
    const double t0 = nowSec();
    double next_t = t0;
    uint64_t n = 0;

    while (true) {
        double t = nowSec() - t0;

        // ── 行驶循环: 0~8s 加速到 9000rpm, 之后巡航波动 ──
        double rpm = (t < 8.0) ? 9000.0 * (t / 8.0)
                               : 7500.0 + 1500.0 * std::sin(t * 0.15);
        double torque = 700 - 350 * std::exp(-t * 0.3) + 150 * std::sin(t * 0.13);
        torque = std::max(0.0, std::min(1000.0, torque));

        fsc::McuStatus st;
        st.motor = motor;
        st.speed_rpm = rpm;
        st.torque_permil = (int)torque;
        st.mode = 1;
        st.mcu_ready = t > 0.5;
        st.precharge = t > 1.2;
        st.selfcheck = t > 0.3;
        st.error_level = 0;
        if (inject_faults) {           // 每 10s 注入 1.5s 过流 / 1s 欠压
            double phase = std::fmod(t, 10.0);
            if (phase > 6.0 && phase < 7.5) { st.faults[fsc::FOC] = true; st.error_level = 1; }
            if (phase > 8.0 && phase < 9.0) { st.faults[fsc::FUV] = true; st.error_level = 2; }
        }

        fsc::McuAnalog an;
        an.motor = motor;
        an.mcu_temp = std::min(120.0, 45 + t * 0.05 + 8 * std::sin(t * 0.05));
        an.motor_temp = std::min(120.0, 35 + t * 0.06 + 6 * std::sin(t * 0.04));
        an.voltage = 355.0 - (torque / 1000.0) * 25 + 5 * std::sin(t * 0.09);
        an.dc_current = torque * 0.12 + 10 * std::sin(t * 0.3);
        an.ac_current = torque * 0.11 + 8 * std::sin(t * 0.3);

        auto b1 = fsc::encode_mcu2vcu1(st);
        auto b2 = fsc::encode_mcu2vcu2(an);

        struct can_frame f1{}, f2{};
        f1.can_id = fsc::MCU2VCU1_IDS[motor - 1] | CAN_EFF_FLAG;  // 扩展帧必须 置位
        f1.can_dlc = 8;
        std::memcpy(f1.data, b1.data(), 8);
        f2.can_id = fsc::MCU2VCU2_IDS[motor - 1] | CAN_EFF_FLAG;
        f2.can_dlc = 8;
        std::memcpy(f2.data, b2.data(), 8);
        if (::write(sock, &f1, sizeof(f1)) < 0 || ::write(sock, &f2, sizeof(f2)) < 0) {
            std::perror("write"); break;
        }
        n += 2;

        // ── 科列 BMS 真实协议模拟 ──
        // SOC 随放电缓慢下降; 总压随负载; 温度缓升; 心跳循环
        double soc_now = 85.0 - t * 0.02;          // 每 50s 掉 1%
        if (soc_now < 5.0) soc_now = 5.0;
        double pack_v = 355.0 - (torque / 1000.0) * 25 + 5 * std::sin(t * 0.09);
        double pack_i = torque * 0.12 + 10 * std::sin(t * 0.3);

        auto sendBms = [&](uint32_t id, const std::array<uint8_t, 8> &b) {
            struct can_frame f{};
            f.can_id = id | CAN_EFF_FLAG;
            f.can_dlc = 8;
            std::memcpy(f.data, b.data(), 8);
            ::write(sock, &f, sizeof(f));
            n += 1;
        };

        fsc::BmsInfo bi;
        bi.voltage = pack_v;
        bi.current = pack_i;
        bi.soc = (int)soc_now;
        bi.soh = 95;
        bi.state = (t > 1.2) ? 5 : 4;              // 预充 → 运行
        bi.alarm_level = 0;
        bi.life = ((int)(t * 100)) & 0xFF;
        sendBms(fsc::BMS_INFO_ID, fsc::encode_bms_info(bi));

        // 低频报文 (250/500/1000ms) 也随 20Hz 主循环附带发送
        fsc::BmsMaxV mv;
        mv.max_cell_mv = 3700; mv.min_cell_mv = 3600;
        mv.max_cell_no = 12; mv.min_cell_no = 3;
        sendBms(fsc::BMS_MAXV_ID, fsc::encode_bms_maxv(mv));

        fsc::BmsMaxT mt;
        mt.max_temp = (int)(30 + t * 0.02); mt.min_temp = (int)(25 + t * 0.02);
        mt.max_temp_no = 1; mt.min_temp_no = 2;
        sendBms(fsc::BMS_MAXT_ID, fsc::encode_bms_maxt(mt));

        fsc::BmsPower pw;
        pw.max_chr_curt = 100; pw.max_dis_curt = 200;
        pw.max_chr_pwr = 30.0; pw.max_dis_pwr = 60.0;
        sendBms(fsc::BMS_POWER_ID, fsc::encode_bms_power(pw));

        fsc::BmsRelay rl;
        rl.pos = (t > 1.2) ? 1 : 0;
        rl.neg = (t > 1.2) ? 1 : 0;
        rl.pre = (t > 1.0 && t < 1.2) ? 1 : 0;
        sendBms(fsc::BMS_RELAY_ID, fsc::encode_bms_relay(rl));

        fsc::BmsAlarm al;
        if (inject_faults) {                       // 每 10s 注入 1s 过压告警
            double phase = std::fmod(t, 10.0);
            if (phase > 4.0 && phase < 5.0) al.cell_ov = 2;
        }
        sendBms(fsc::BMS_ALARM_ID, fsc::encode_bms_alarm(al));

        fsc::BmsCellV cv;
        cv.frame = 0;
        for (int i = 0; i < 4; ++i) cv.mv[i] = (uint16_t)(3700 - i * 10);
        sendBms(fsc::BMS_CELLV_BASE, fsc::encode_bms_cellv(cv));
        fsc::BmsCellT ct;
        ct.frame = 0;
        for (int i = 0; i < 8; ++i) ct.c[i] = (int)(30 + t * 0.02 - i);
        sendBms(fsc::BMS_CELLT_BASE, fsc::encode_bms_cellt(ct));

        if (n % (uint64_t)(rate * 2) == 0) {
            std::printf("\r[SIM] rpm=%7.0f torq=%4d‰ V=%6.1fV I=%6.1fA "
                        "T_mcu=%5.1f°C T_mot=%5.1f°C faults=%s SOC=%3.0f%%   ",
                        st.speed_rpm, st.torque_permil, an.voltage, an.dc_current,
                        an.mcu_temp, an.motor_temp,
                        (st.faults[fsc::FOC] || st.faults[fsc::FUV]) ? "FOC/FUV" : "-",
                        soc_now);
            std::fflush(stdout);
        }

        next_t += dt;
        double sleep = next_t - nowSec();
        if (sleep > 0) ::usleep((useconds_t)(sleep * 1e6));
    }
    ::close(sock);
    return 0;
}
