// FS Dashboard — 测试平台 (Test Bench)
// =====================================
// 交互式 CAN 报文模拟器: 在 GUI 上调节车辆参数状态, 实时编码成
// MCU/VCU/BMS 报文从一路 CAN 发出, 供另一路 CAN 上的仪表盘解码显示。
//
//   test_bench 发送 (默认 can0)  →  CAN 总线  →  仪表盘接收 (can0)
//
// 模拟的报文 (can_protocol 编码):
//   MCU2VCU1 / MCU2VCU2  (电机控制器)   BMS2VCU  (电池)
//   VCU2DASH (BSPD/制动/赛段)           VCU2MCU1 (下行控制)
//
// 用法:
//   ./test_bench                                  # 发送到 can0
//   ./test_bench --channel can0                   # 指定发送通道
//   ./test_bench --motor 2                        # 默认模拟电机号
//   ./test_bench --snapshot                       # 启动后保存一帧截图 test_bench_snapshot.bmp
// 操作: 拖动滑块调数值, 点击方块开关; 空格=暂停发送; ESC=退出
//
// 编译: make test_bench
#include "can_protocol.h"

#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/file.h>
#include <fcntl.h>
#include <net/if.h>
#include <unistd.h>
#include <linux/can.h>
#include <linux/can/raw.h>

// ─────────────────────────── 常量 / 布局 ───────────────────────────
static const int W = 1600, H = 920;
static const char *FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf";
static const char *FONT_MONO = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf";

struct Col { Uint8 r, g, b; };
static const Col BG     = {0x10, 0x10, 0x10};
static const Col PANEL  = {0x1A, 0x1A, 0x1A};
static const Col GREEN  = {0x00, 0xE0, 0x50};
static const Col RED    = {0xFF, 0x40, 0x40};
static const Col YELLOW = {0xFF, 0xD7, 0x00};
static const Col WHITE  = {0xFF, 0xFF, 0xFF};
static const Col GRAY   = {0x88, 0x88, 0x88};
static const Col LGRAY  = {0xC0, 0xC0, 0xC0};
static const Col TRACK  = {0x30, 0x30, 0x30};
static const Col CYAN   = {0x4D, 0xA3, 0xFF};

static const int MARGIN = 16, GAP = 10, TOP = 64, BOTTOM = 64;
static const int PANEL_W = (W - MARGIN * 2 - GAP * 4) / 5;
static const int PANEL_H = H - TOP - BOTTOM;
static const int ROW_H = 46;

// ─────────────────────────── 参数模型 ───────────────────────────
struct Params {
    // MCU 驱动 (MCU2VCU1)
    double motor = 1.0;
    double speed_rpm = 1000.0;
    double torque = 300.0;
    double mode = 1.0;
    bool   ready = true, precharge = true, selfcheck = true;
    double error_level = 0.0;
    std::array<bool, 8> mcu_faults{};      // 顺序同 Fault 枚举
    // 电气 (MCU2VCU2)
    double mcu_temp = 45.0, motor_temp = 35.0;
    double voltage = 355.0, dc_current = 10.0, ac_current = 9.0;
    // BMS (科列真实协议)
    double soc = 85.0, soh = 95.0;
    double pack_voltage = 355.0, pack_current = 10.0;
    double state = 5.0;            // 电池状态 1~7
    double alarm_level = 0.0;      // 告警等级 0~4
    double max_cell_v = 3700.0, min_cell_v = 3600.0;   // mV
    double max_temp = 30.0, min_temp = 25.0;           // ℃
    double chr_curt = 100.0, dis_curt = 200.0;         // 限流 A
    double chr_pwr = 30.0, dis_pwr = 60.0;             // 限功率 kW
    double pos_rly = 1.0, neg_rly = 1.0, pre_rly = 0.0;  // 继电器 0开1闭2故障
    double chr_state = 0.0;                            // 充电状态
    bool   alarm_cell_ov = false;                      // 告警: 单体过压
    bool   bms_off = false;                            // 模拟 BMS 通信断开
    // VCU2DASH
    double brake_pressure = 0.0;
    double sector1 = 0.0, sector2 = 0.0;
    bool   bspd = false;
    // VCU2MCU1 (下行)
    double speed_limit = 10000.0;
    double torque_cmd = 300.0;
    double control_mode = 1.0, gear = 1.0;
    // 发送
    double rate = 20.0;
    bool   send_mcu = true, send_bms = true, send_vcudash = true, send_vcu = true;
    bool   paused = false;
};

// ─────────────────────────── 控件系统 ───────────────────────────
struct Ctrl {
    enum Kind { SLIDER, TOGGLE } kind;
    const char *label;
    double *dval;             // slider
    bool   *bval;             // toggle
    double vmin, vmax, step;
    const char *fmt;          // 值格式, 如 "%.0f"
    const char *unit;
    SDL_Rect rect;            // 交互区 (滑块轨道 / 开关方块)
};

static std::vector<Ctrl> g_ctrls;
static int g_drag = -1;       // 正在拖动的控件索引
static Params g_ui;           // UI 线程读写
static Params g_shared;       // TX 线程读取
static std::mutex g_mtx;

static double g_nowSec() {
    struct timespec ts;
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

// ─────────────────────────── 渲染工具 ───────────────────────────
static SDL_Renderer *g_ren = nullptr;
static void setCol(const Col &c) { SDL_SetRenderDrawColor(g_ren, c.r, c.g, c.b, 255); }
static void fillRect(int x, int y, int w, int h, const Col &c) {
    setCol(c); SDL_Rect r{x, y, w, h}; SDL_RenderFillRect(g_ren, &r);
}

static TTF_Font *g_font = nullptr;
static TTF_Font *g_fontMono = nullptr;
static void drawText(const char *s, int sz, const Col &c, int x, int y,
                     bool right = false, bool mono = false) {
    (void)sz;   // 固定字号 20, 保留参数便于将来缩放
    TTF_Font *f = mono ? g_fontMono : g_font;
    SDL_Surface *surf = TTF_RenderUTF8_Blended(f, s, SDL_Color{c.r, c.g, c.b, 255});
    if (!surf) return;
    SDL_Texture *tex = SDL_CreateTextureFromSurface(g_ren, surf);
    int tw = surf->w, th = surf->h;
    SDL_FreeSurface(surf);
    SDL_Rect dst{right ? x - tw : x, y - th / 2, tw, th};
    SDL_RenderCopy(g_ren, tex, nullptr, &dst);
    SDL_DestroyTexture(tex);
}

// 面板: 标题 + 控件
struct Panel {
    int x, y, w, h;
    const char *title;
};

// 注册控件 (返回控件索引)
static int addSlider(const char *label, double *v, double lo, double hi,
                     double step, const char *fmt, const char *unit, SDL_Rect r) {
    g_ctrls.push_back({Ctrl::SLIDER, label, v, nullptr, lo, hi, step, fmt, unit, r});
    return (int)g_ctrls.size() - 1;
}
static int addToggle(const char *label, bool *v, SDL_Rect r) {
    g_ctrls.push_back({Ctrl::TOGGLE, label, nullptr, v, 0, 0, 0, "", "", r});
    return (int)g_ctrls.size() - 1;
}

// 在面板内放一个控件行
static void ctrlRow(Panel &p, int idx, SDL_Rect *r) {
    int y = p.y + 44 + idx * ROW_H;
    *r = {p.x + 14, y, p.w - 28, ROW_H};
}

static void drawSlider(const Ctrl &c) {
    int x = c.rect.x, y = c.rect.y;
    int labW = 118, trackW = 96, valW = 52;
    drawText(c.label, 20, LGRAY, x, y + 10);
    double ratio = (c.vmax > c.vmin) ? (*c.dval - c.vmin) / (c.vmax - c.vmin) : 0;
    ratio = std::max(0.0, std::min(1.0, ratio));
    // 轨道
    int tx = x + labW, tw = trackW, th = 12, ty = y + 4;
    fillRect(tx, ty, tw, th, TRACK);
    if (ratio > 0) fillRect(tx, ty, (int)(tw * ratio), th, GREEN);
    // 把手
    int hx = tx + (int)(tw * ratio);
    fillRect(hx - 3, ty - 3, 6, th + 6, WHITE);
    // 值
    char buf[32];
    std::snprintf(buf, sizeof(buf), c.fmt, *c.dval);
    char full[64];
    std::snprintf(full, sizeof(full), "%s%s", buf, c.unit);
    drawText(full, 20, YELLOW, x + labW + trackW + valW, y + 10, true, true);
}

static void drawToggle(const Ctrl &c) {
    int x = c.rect.x, y = c.rect.y;
    drawText(c.label, 20, LGRAY, x, y + 10);
    int bx = x + 118, bw = 96, bh = 26, by = y;
    fillRect(bx, by, bw, bh, *c.bval ? GREEN : TRACK);
    drawText(*c.bval ? "ON" : "OFF", 18, *c.bval ? Col{0x00, 0x30, 0x10} : GRAY,
             bx + bw / 2, by + bh / 2);
}

// 滑块点击/拖动 → 值
static void sliderFromX(Ctrl &c, int mx) {
    int tx = c.rect.x + 118, tw = 96;
    double ratio = (double)(mx - tx) / tw;
    ratio = std::max(0.0, std::min(1.0, ratio));
    double v = c.vmin + ratio * (c.vmax - c.vmin);
    if (c.step > 0) v = std::round(v / c.step) * c.step;
    *c.dval = v;
}

// ─────────────────────────── CAN 发送 ───────────────────────────
static int openCan(const std::string &ch, std::vector<std::string> &errs) {
    int s = ::socket(PF_CAN, SOCK_RAW, CAN_RAW);
    if (s < 0) { errs.push_back(ch + ": socket() 失败"); return -1; }
    struct ifreq ifr;
    std::memset(&ifr, 0, sizeof(ifr));
    std::strncpy(ifr.ifr_name, ch.c_str(), IFNAMSIZ - 1);
    if (::ioctl(s, SIOCGIFINDEX, &ifr) < 0) {
        errs.push_back(ch + ": 接口不存在 (sudo ip link set " + ch + " up ...)");
        ::close(s); return -1;
    }
    struct sockaddr_can addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.can_family = AF_CAN;
    addr.can_ifindex = ifr.ifr_ifindex;
    if (::bind(s, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        errs.push_back(ch + ": bind() 失败");
        ::close(s); return -1;
    }
    return s;
}

static void sendFrame(int sock, uint32_t id, const std::array<uint8_t, 8> &data) {
    struct can_frame f{};
    f.can_id = id | CAN_EFF_FLAG;
    f.can_dlc = 8;
    std::memcpy(f.data, data.data(), 8);
    ::write(sock, &f, sizeof(f));
}

static std::atomic<bool> g_txRun{true};
static std::atomic<uint64_t> g_txCount{0};

static void txLoop(int sock) {
    double next = 0;
    while (g_txRun.load()) {
        double t = g_nowSec();
        Params p;
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            p = g_shared;
        }
        if (!p.paused && p.rate > 0) {
            if (next <= 0 || t >= next) {
                if (next <= 0) next = t;
                next += 1.0 / p.rate;

                if (p.send_mcu) {
                    fsc::McuStatus s;
                    s.motor = (int)p.motor;
                    s.speed_rpm = p.speed_rpm;
                    s.torque_permil = (int)p.torque;
                    s.mode = (int)p.mode;
                    s.mcu_ready = p.ready;
                    s.precharge = p.precharge;
                    s.selfcheck = p.selfcheck;
                    s.error_level = (int)p.error_level;
                    s.faults = p.mcu_faults;
                    sendFrame(sock, fsc::MCU2VCU1_IDS[(int)p.motor - 1], fsc::encode_mcu2vcu1(s));

                    fsc::McuAnalog a;
                    a.motor = (int)p.motor;
                    a.mcu_temp = p.mcu_temp;
                    a.motor_temp = p.motor_temp;
                    a.voltage = p.voltage;
                    a.dc_current = p.dc_current;
                    a.ac_current = p.ac_current;
                    sendFrame(sock, fsc::MCU2VCU2_IDS[(int)p.motor - 1], fsc::encode_mcu2vcu2(a));
                    g_txCount.fetch_add(2);
                }
                if (p.send_bms && !p.bms_off) {
                    // ── 科列 BMS 真实协议 ──
                    // INFO @10ms 总压/总流/SOC/SOH/状态/告警等级/心跳
                    fsc::BmsInfo bi;
                    bi.voltage = p.pack_voltage;
                    bi.current = p.pack_current;
                    bi.soc = (int)p.soc;
                    bi.soh = (int)p.soh;
                    bi.state = (int)p.state;
                    bi.alarm_level = (int)p.alarm_level;
                    bi.life = (int)(g_txCount.load() & 0xFF);
                    sendFrame(sock, fsc::BMS_INFO_ID, fsc::encode_bms_info(bi));

                    // MAXV @250ms 最高/最低单体电压
                    fsc::BmsMaxV mv;
                    mv.max_cell_mv = (int)p.max_cell_v;
                    mv.min_cell_mv = (int)p.min_cell_v;
                    mv.max_cell_no = 12;
                    mv.min_cell_no = 3;
                    sendFrame(sock, fsc::BMS_MAXV_ID, fsc::encode_bms_maxv(mv));

                    // MAXT @500ms 最高/最低温度
                    fsc::BmsMaxT mt;
                    mt.max_temp = (int)p.max_temp;
                    mt.min_temp = (int)p.min_temp;
                    mt.max_temp_no = 1;
                    mt.min_temp_no = 2;
                    sendFrame(sock, fsc::BMS_MAXT_ID, fsc::encode_bms_maxt(mt));

                    // RELAY @500ms 继电器状态
                    fsc::BmsRelay rl;
                    rl.pos = (int)p.pos_rly;
                    rl.neg = (int)p.neg_rly;
                    rl.pre = (int)p.pre_rly;
                    rl.chr_state = (int)p.chr_state;
                    sendFrame(sock, fsc::BMS_RELAY_ID, fsc::encode_bms_relay(rl));

                    // POWER @100ms 充放电限流限功率
                    fsc::BmsPower pw;
                    pw.max_chr_curt = (int)p.chr_curt;
                    pw.max_dis_curt = (int)p.dis_curt;
                    pw.max_chr_pwr = p.chr_pwr;
                    pw.max_dis_pwr = p.dis_pwr;
                    sendFrame(sock, fsc::BMS_POWER_ID, fsc::encode_bms_power(pw));

                    // ALARM @1s 告警
                    fsc::BmsAlarm al;
                    al.cell_ov = p.alarm_cell_ov ? 1 : 0;
                    sendFrame(sock, fsc::BMS_ALARM_ID, fsc::encode_bms_alarm(al));

                    // CELLV / CELLT 各 1 帧 (代表第 1 组)
                    fsc::BmsCellV cv;
                    cv.frame = 0;
                    for (int i = 0; i < 4; ++i) cv.mv[i] = (uint16_t)(p.max_cell_v - i * 10);
                    sendFrame(sock, fsc::BMS_CELLV_BASE, fsc::encode_bms_cellv(cv));
                    fsc::BmsCellT ct;
                    ct.frame = 0;
                    for (int i = 0; i < 8; ++i) ct.c[i] = (int)(p.max_temp - i);
                    sendFrame(sock, fsc::BMS_CELLT_BASE, fsc::encode_bms_cellt(ct));

                    g_txCount.fetch_add(8);
                }
                if (p.send_vcudash) {
                    fsc::VcuDash d;
                    d.bspd = p.bspd;
                    d.brake_active = p.brake_pressure > 0.5;
                    d.brake_pressure = p.brake_pressure;
                    d.sector1 = p.sector1;
                    d.sector2 = p.sector2;
                    sendFrame(sock, fsc::VCU2DASH_ID, fsc::encode_vcudash(d));
                    g_txCount.fetch_add(1);
                }
                if (p.send_vcu) {
                    fsc::VcuCmd c;
                    c.motor = (int)p.motor;
                    c.speed_limit = p.speed_limit;
                    c.torque_cmd = (int)p.torque_cmd;
                    c.control_mode = (int)p.control_mode;
                    c.gear = (int)p.gear;
                    sendFrame(sock, fsc::VCU2MCU1_IDS[(int)p.motor - 1], fsc::encode_vcu2mcu1(c));
                    g_txCount.fetch_add(1);
                }
            }
        }
        ::usleep(2000);
    }
}

// ─────────────────────────── 主程序 ───────────────────────────
static void usage(const char *argv0) {
    std::printf(
        "FS Dashboard 测试平台 — 交互式 CAN 报文模拟器\n"
        "用法: %s [--channel can0] [--motor 1..4]\n"
        "操作: 拖滑块/点开关 → 实时编码发送; 空格=暂停; ESC=退出\n",
        argv0);
}

int main(int argc, char **argv) { return 1;
    std::string channel = "can0";
    bool save_snapshot = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--channel" && i + 1 < argc) channel = argv[++i];
        else if (a == "--motor" && i + 1 < argc) g_ui.motor = atoi(argv[++i]);
        else if (a == "--snapshot") save_snapshot = true;
        else if (a == "--help" || a == "-h") { usage(argv[0]); return 0; }
        else { std::fprintf(stderr, "未知参数: %s\n", a.c_str()); return 1; }
    }

    // ── 单实例保护: 防止多个 test_bench 同时发送 (会导致总线永不停, NO DATA 不触发) ──
    int lock_fd = ::open("/tmp/fs_test_bench.lock", O_CREAT | O_RDWR, 0666);
    if (lock_fd < 0 || ::flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
        std::printf("[TB] 已有 test_bench 在运行! 请先退出它再启动:\n"
                    "    pkill -f test_bench\n");
        return 1;
    }
    if (g_ui.motor < 1 || g_ui.motor > 4) g_ui.motor = 1;

    std::vector<std::string> errs;
    int sock = openCan(channel, errs);
    if (sock < 0) {
        std::printf("[TB] 无法打开发送通道 %s:\n", channel.c_str());
        for (const auto &e : errs) std::printf("  %s\n", e.c_str());
        std::printf("[TB] 降级为预览模式 (不发送)。\n");
    }
    if (SDL_Init(SDL_INIT_VIDEO) < 0) { std::fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
    if (TTF_Init() < 0) { std::fprintf(stderr, "TTF: %s\n", TTF_GetError()); return 1; }
    g_font = TTF_OpenFont(FONT, 20);
    g_fontMono = TTF_OpenFont(FONT_MONO, 20);
    if (!g_font || !g_fontMono) { std::fprintf(stderr, "字体加载失败\n"); return 1; }
    SDL_Window *win = SDL_CreateWindow("FS Dashboard — Test Bench (CAN Simulator)",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, W, H, 0);
    if (!win) { std::fprintf(stderr, "窗口创建失败: %s\n", SDL_GetError()); return 1; }
    g_ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    if (!g_ren) g_ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);

    // ── 布局: 5 个面板 ──
    Panel panels[5];
    for (int i = 0; i < 5; ++i) {
        panels[i].x = MARGIN + i * (PANEL_W + GAP);
        panels[i].y = TOP;
        panels[i].w = PANEL_W;
        panels[i].h = PANEL_H;
    }
    panels[0].title = "MCU DRIVE";
    panels[1].title = "MCU FAULTS";
    panels[2].title = "ELECTRICAL";
    panels[3].title = "BMS";
    panels[4].title = "VCU / DASH";

    // ── 控件 ──
    int ci = 0;
    SDL_Rect r;
    // 面板 1: 驱动
    ctrlRow(panels[0], ci++, &r); addSlider("Motor", &g_ui.motor, 1, 4, 1, "%.0f", "", r);
    ctrlRow(panels[0], ci++, &r); addSlider("RPM", &g_ui.speed_rpm, 0, 12000, 0, "%.0f", "", r);
    ctrlRow(panels[0], ci++, &r); addSlider("Torque", &g_ui.torque, 0, 1000, 0, "%.0f", "", r);
    ctrlRow(panels[0], ci++, &r); addSlider("Mode", &g_ui.mode, 0, 3, 1, "%.0f", "", r);
    ctrlRow(panels[0], ci++, &r); addSlider("ErrLv", &g_ui.error_level, 0, 3, 1, "%.0f", "", r);
    ctrlRow(panels[0], ci++, &r); addToggle("MCU Ready", &g_ui.ready, r);
    ctrlRow(panels[0], ci++, &r); addToggle("Precharge", &g_ui.precharge, r);
    ctrlRow(panels[0], ci++, &r); addToggle("Selfcheck", &g_ui.selfcheck, r);
    // 面板 2: MCU 故障
    const char *fl[] = {"RS Resolver", "OC OverCurr", "OV OverVolt", "12V LowV",
                        "UV UnderVolt", "OP OverPwr", "MT MCU Hot", "IT Mot Hot"};
    for (int i = 0; i < 8; ++i) {
        ctrlRow(panels[1], ci++, &r); addToggle(fl[i], &g_ui.mcu_faults[i], r);
    }
    // 面板 3: 电气
    ci = 0;
    ctrlRow(panels[2], ci++, &r); addSlider("MCU Temp C", &g_ui.mcu_temp, -50, 200, 0, "%.0f", "", r);
    ctrlRow(panels[2], ci++, &r); addSlider("Mot Temp C", &g_ui.motor_temp, -50, 200, 0, "%.0f", "", r);
    ctrlRow(panels[2], ci++, &r); addSlider("Bus Volt V", &g_ui.voltage, 0, 1000, 0, "%.0f", "", r);
    ctrlRow(panels[2], ci++, &r); addSlider("DC Cur A", &g_ui.dc_current, -400, 400, 0, "%.1f", "", r);
    ctrlRow(panels[2], ci++, &r); addSlider("AC Cur A", &g_ui.ac_current, -400, 400, 0, "%.1f", "", r);
    // 面板 4: BMS (科列真实协议)
    ci = 0;
    ctrlRow(panels[3], ci++, &r); addSlider("SOC %", &g_ui.soc, 0, 100, 0, "%.0f", "", r);
    ctrlRow(panels[3], ci++, &r); addSlider("SOH %", &g_ui.soh, 0, 100, 0, "%.0f", "", r);
    ctrlRow(panels[3], ci++, &r); addSlider("Pack V", &g_ui.pack_voltage, 0, 1000, 0, "%.0f", "", r);
    ctrlRow(panels[3], ci++, &r); addSlider("Pack I A", &g_ui.pack_current, -400, 400, 0, "%.1f", "", r);
    ctrlRow(panels[3], ci++, &r); addSlider("State", &g_ui.state, 1, 7, 1, "%.0f", "", r);
    ctrlRow(panels[3], ci++, &r); addSlider("AlarmLv", &g_ui.alarm_level, 0, 4, 1, "%.0f", "", r);
    ctrlRow(panels[3], ci++, &r); addSlider("MaxCellV mV", &g_ui.max_cell_v, 2500, 4500, 0, "%.0f", "", r);
    ctrlRow(panels[3], ci++, &r); addSlider("MinCellV mV", &g_ui.min_cell_v, 2500, 4500, 0, "%.0f", "", r);
    ctrlRow(panels[3], ci++, &r); addSlider("MaxTemp C", &g_ui.max_temp, -40, 120, 0, "%.0f", "", r);
    ctrlRow(panels[3], ci++, &r); addSlider("MinTemp C", &g_ui.min_temp, -40, 120, 0, "%.0f", "", r);
    ctrlRow(panels[3], ci++, &r); addSlider("ChrLim A", &g_ui.chr_curt, 0, 1000, 0, "%.0f", "", r);
    ctrlRow(panels[3], ci++, &r); addSlider("DisLim A", &g_ui.dis_curt, 0, 1000, 0, "%.0f", "", r);
    ctrlRow(panels[3], ci++, &r); addSlider("PosRly", &g_ui.pos_rly, 0, 2, 1, "%.0f", "", r);
    ctrlRow(panels[3], ci++, &r); addSlider("NegRly", &g_ui.neg_rly, 0, 2, 1, "%.0f", "", r);
    ctrlRow(panels[3], ci++, &r); addSlider("PreRly", &g_ui.pre_rly, 0, 2, 1, "%.0f", "", r);
    ctrlRow(panels[3], ci++, &r); addToggle("BMS Off (断连)", &g_ui.bms_off, r);
    // 面板 5: VCU/DASH
    ci = 0;
    ctrlRow(panels[4], ci++, &r); addSlider("Brake bar", &g_ui.brake_pressure, 0, 60, 0, "%.1f", "", r);
    ctrlRow(panels[4], ci++, &r); addSlider("Sector1 s", &g_ui.sector1, 0, 60, 0, "%.2f", "", r);
    ctrlRow(panels[4], ci++, &r); addSlider("Sector2 s", &g_ui.sector2, 0, 60, 0, "%.2f", "", r);
    ctrlRow(panels[4], ci++, &r); addToggle("BSPD Fault", &g_ui.bspd, r);
    ctrlRow(panels[4], ci++, &r); addSlider("SpdLimit", &g_ui.speed_limit, 0, 12000, 0, "%.0f", "", r);
    ctrlRow(panels[4], ci++, &r); addSlider("TrqCmd", &g_ui.torque_cmd, 0, 1000, 0, "%.0f", "", r);
    ctrlRow(panels[4], ci++, &r); addSlider("CtrlMode", &g_ui.control_mode, 0, 3, 1, "%.0f", "", r);
    ctrlRow(panels[4], ci++, &r); addSlider("Gear", &g_ui.gear, 0, 3, 1, "%.0f", "", r);

    // ── 发送线程 ──
    g_shared = g_ui;
    std::thread tx;
    if (sock >= 0) tx = std::thread(txLoop, sock);

    std::printf("[TB] 测试平台启动: 发送通道=%s 电机=M%d (Ctrl+C/ESC 退出)\n",
                channel.c_str(), (int)g_ui.motor);

    bool running = true;
    int frame = 0;
    SDL_Rect quitBtn{W - 130, H - 56, 110, 40};   // QUIT 按钮
    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) running = false;
            else if (e.type == SDL_KEYDOWN) {
                if (e.key.keysym.sym == SDLK_ESCAPE) running = false;
                else if (e.key.keysym.sym == SDLK_SPACE) {
                    std::lock_guard<std::mutex> lk(g_mtx);
                    g_shared.paused = !g_shared.paused;
                    g_ui.paused = g_shared.paused;
                }
            } else if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1) {
                // QUIT 按钮
                if (e.button.x >= quitBtn.x && e.button.x < quitBtn.x + quitBtn.w &&
                    e.button.y >= quitBtn.y && e.button.y < quitBtn.y + quitBtn.h) {
                    running = false;
                    continue;
                }
                for (size_t i = 0; i < g_ctrls.size(); ++i) {
                    auto &c = g_ctrls[i];
                    if (e.button.x >= c.rect.x && e.button.x < c.rect.x + c.rect.w &&
                        e.button.y >= c.rect.y && e.button.y < c.rect.y + c.rect.h) {
                        if (c.kind == Ctrl::SLIDER) {
                            sliderFromX(c, e.button.x);
                            g_drag = (int)i;
                        } else {
                            *c.bval = !*c.bval;
                        }
                        break;
                    }
                }
            } else if (e.type == SDL_MOUSEMOTION && g_drag >= 0 &&
                       (e.motion.state & SDL_BUTTON_LMASK)) {
                sliderFromX(g_ctrls[g_drag], e.motion.x);
            } else if (e.type == SDL_MOUSEBUTTONUP && e.button.button == 1) {
                g_drag = -1;
            }
        }

        // UI 参数 → 共享 (锁内拷贝)
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            g_shared = g_ui;
            g_shared.paused = g_ui.paused;
        }

        // ── 渲染 ──
        fillRect(0, 0, W, H, BG);
        drawText("FS DASHBOARD — TEST BENCH", 30, WHITE, W / 2 - 300, 30);

        for (int i = 0; i < 5; ++i) {
            Panel &p = panels[i];
            fillRect(p.x, p.y, p.w, p.h, PANEL);
            fillRect(p.x, p.y, p.w, 3, GREEN);
            drawText(p.title, 22, CYAN, p.x + 14, p.y + 18);
        }
        for (auto &c : g_ctrls) {
            if (c.kind == Ctrl::SLIDER) drawSlider(c);
            else drawToggle(c);
        }

        // 底部状态栏
        char st[160];
        bool paused;
        double rate;
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            paused = g_shared.paused;
            rate = g_shared.rate;
        }
        std::snprintf(st, sizeof(st),
                      "TX: %s  |  M%d  |  %llu frames  |  %.0f Hz  |  %s",
                      channel.c_str(), (int)g_ui.motor,
                      (unsigned long long)g_txCount.load(), rate,
                      paused ? "PAUSED" : (sock >= 0 ? "SENDING" : "PREVIEW (no CAN)"));
        drawText(st, 20, sock >= 0 ? GREEN : RED, W / 2, H - 30, true, true);
        drawText("L-click drag = value   Space = pause   ESC = quit",
                 16, GRAY, W / 2 - 600, H - 50);

        // QUIT 按钮
        fillRect(quitBtn.x, quitBtn.y, quitBtn.w, quitBtn.h, RED);
        drawText("QUIT", 22, WHITE, quitBtn.x + quitBtn.w / 2, quitBtn.y + quitBtn.h / 2);

        SDL_RenderPresent(g_ren);

        // 快照 (验证 GUI 渲染)
        if (save_snapshot && frame == 3) {
            SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, W, H, 32, SDL_PIXELFORMAT_RGBA32);
            if (surf) {
                SDL_RenderReadPixels(g_ren, nullptr, SDL_PIXELFORMAT_RGBA32,
                                     surf->pixels, surf->pitch);
                SDL_SaveBMP(surf, "test_bench_snapshot.bmp");
                SDL_FreeSurface(surf);
                std::printf("[TB] 快照已保存: test_bench_snapshot.bmp\n");
                std::fflush(stdout);
            }
        }
        frame++;
        SDL_Delay(16);
    }

    g_txRun.store(false);
    if (tx.joinable()) tx.join();
    if (sock >= 0) ::close(sock);
    if (lock_fd >= 0) { ::flock(lock_fd, LOCK_UN); ::close(lock_fd); }
    SDL_DestroyRenderer(g_ren);
    SDL_DestroyWindow(win);
    TTF_Quit();
    SDL_Quit();
    return 0;
}
