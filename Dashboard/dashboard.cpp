// FS Dashboard — 赛车仪表盘 (C++ / SDL2 + SocketCAN)
// ===================================================
// 外观与 dashboard.py (v23) 完全一致:
//   - 黑底 + 绿色斜纹侧条(宽180) + 白色窄速度框(居中)
//   - 顶部 BAT/INV 温度条顶左右角, 中间 3 状态灯
//   - 左侧 RPM 纵置条 0~4k (含红线区), 右侧信息面板 4 项(VOLTS/AMPS/POWER/BRAKE)
//   - 白框内: 大计时器 + 3 赛段色块 + 大速度 + 75/25 功率条 + G力球
//   - 中间两蓝色能量条(LVGL 风格), 底部故障灯(含 BSPD) + 对称 SOC 条
// CAN 实时模式: AF_CAN 原始套接字线程监听 can0/can0, 按 can_protocol 解码。
//
// 用法:
//   ./dashboard                       # DEMO 模式
//   ./dashboard --can                 # 监听 can0, 自动选择电机
//   ./dashboard --can --channel can0 --motor 1 --kmh-per-rpm 0.012
//   ./dashboard --can --fullscreen
//
// 编译: make dashboard
#include "can_protocol.h"
#include "car_state.h"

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
#include <unordered_map>
#include <vector>

#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <net/if.h>
#include <unistd.h>
#include <linux/can.h>
#include <linux/can/raw.h>

// ─────────────────────────── 常量 ────────────────────────────
static const int W = 1920, H = 1080, FPS = 60;
static const char *FONT_MONO = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf";
static const char *FONT_SANS = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf";

struct Col { Uint8 r, g, b; };
static const Col BG     = {0x00, 0x00, 0x00};
static const Col ORANGE = {0xFF, 0x8C, 0x00};
static const Col WHITE  = {0xFF, 0xFF, 0xFF};
static const Col GREEN  = {0x00, 0xE0, 0x50};
static const Col RED    = {0xFF, 0x00, 0x00};
static const Col YELLOW = {0xFF, 0xD7, 0x00};
static const Col CYAN   = {0x4D, 0xA3, 0xFF};
static const Col LIME   = {0xB5, 0xE6, 0x1D};
static const Col DARK   = {0x1A, 0x1A, 0x1A};
static const Col GRAY   = {0x80, 0x80, 0x80};
static const Col LGRAY  = {0xC0, 0xC0, 0xC0};
static const Col BARS   = {0x30, 0x30, 0x30};
static const Col DRED   = {0x40, 0x00, 0x00};
static const Col STRIPE = {0x00, 0x60, 0x18};  // 侧边斜纹深绿
static const Col SECT_P = {0xA0, 0x20, 0xF0};  // 赛段紫
static const Col SECT_Y = {0xFF, 0xD7, 0x00};  // 赛段黄

// ─────────────────────────── 数据模型 ────────────────────────
// 车辆状态/派生/诊断/新鲜度已抽到中间层 car_state.h (CarState),
// 本文件只保留: CAN 读取层 (CanBridge) + 显示层 (SDL2 渲染)。

// ─────────────────────────── CAN 桥 ──────────────────────────
class CanBridge {
public:
    bool open(const std::vector<std::string> &channels) {
        for (const auto &ch : channels) {
            int s = ::socket(PF_CAN, SOCK_RAW, CAN_RAW);
            if (s < 0) { errors_.push_back(ch + ": socket() 失败"); continue; }
            struct ifreq ifr;
            std::memset(&ifr, 0, sizeof(ifr));
            std::strncpy(ifr.ifr_name, ch.c_str(), IFNAMSIZ - 1);
            if (::ioctl(s, SIOCGIFINDEX, &ifr) < 0) {
                errors_.push_back(ch + ": 接口不存在 (ip link set " + ch + " up)");
                ::close(s); continue;
            }
            struct sockaddr_can addr;
            std::memset(&addr, 0, sizeof(addr));
            addr.can_family = AF_CAN;
            addr.can_ifindex = ifr.ifr_ifindex;
            if (::bind(s, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
                errors_.push_back(ch + ": bind() 失败"); ::close(s); continue;
            }
            int on = 1;
            ::setsockopt(s, SOL_CAN_RAW, CAN_RAW_FD_FRAMES, &on, sizeof(on)); // 兼容 FD 帧
            struct timeval tv = {0, 50000};                                    // 50ms 超时
            ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            fds_.push_back(s);
        }
        return !fds_.empty();
    }

    void start() {
        running_ = true;
        th_ = std::thread([this] { loop(); });
    }
    void stop() {
        running_ = false;
        if (th_.joinable()) th_.join();
        for (int fd : fds_) ::close(fd);
        fds_.clear();
    }

    const std::vector<std::string> &errors() const { return errors_; }

private:
    void loop() {
        std::vector<int> fds = fds_;
        while (running_) {
            for (int fd : fds) {
                canfd_frame frm;
                ssize_t n = ::recv(fd, &frm, sizeof(frm), 0);
                if (n <= 0) continue;          // 超时 / 错误
                if (frm.can_id & (CAN_RTR_FLAG | CAN_ERR_FLAG)) continue;
                const uint32_t maya_id = frm.can_id & CAN_EFF_MASK;
                if ((frm.can_id & CAN_EFF_FLAG) && (maya_id == 0x200110 || maya_id == 0x1000F0)) {
                    if (n >= static_cast<ssize_t>(CAN_MTU) && frm.len == 8
                        && (motor_fix_ == 0 || motor_fix_ == 1)) {
                        st_.onFrameRx();
                        st_.onMayaFrame(maya_id, frm.data);
                    }
                    continue;
                }
                uint8_t len = (uint8_t)std::min<ssize_t>(n - offsetof(canfd_frame, data), 8);
                if (len < 8) continue;          // 本协议要求 8 字节
                // can_id 含标志位 (CAN_EFF_FLAG=0x80000000), 必须掩码取真实仲裁 ID
                onFrame(frm.can_id & CAN_EFF_MASK, frm.data);
            }
        }
    }

    void onFrame(uint32_t can_id, const uint8_t *data) {
        const char *name = nullptr;
        int motor = 0;
        if (!fsc::lookupId(can_id, &name, &motor)) return;
        if (motor_fix_ && motor != 0 && motor != motor_fix_) return;

        st_.onFrameRx();   // 接收统计 (速率/总数)
        fsc::McuStatus s;
        fsc::McuAnalog a;
        fsc::VcuCmd c;
        fsc::BmsStatus b;
        fsc::VcuDash vd;
        fsc::decode_frame(can_id, data, &name, &s, &a, &c, &b, &vd);
        if (std::strcmp(name, "MCU2VCU1") == 0)      st_.onMcuStatus(motor, s);
        else if (std::strcmp(name, "MCU2VCU2") == 0) st_.onMcuAnalog(motor, a);
        else if (std::strcmp(name, "BMS2VCU") == 0)  st_.onBms(b);
        else if (std::strcmp(name, "VCU2DASH") == 0) st_.onVcuDash(vd);
        // ── 科列 BMS 真实协议 ──
        else if (std::strcmp(name, "BMS_INFO") == 0) {
            st_.onBmsInfo(fsc::decode_bms_info(data));
        } else if (std::strcmp(name, "BMS_MAXV") == 0) {
            st_.onBmsMaxV(fsc::decode_bms_maxv(data));
        } else if (std::strcmp(name, "BMS_MAXT") == 0) {
            st_.onBmsMaxT(fsc::decode_bms_maxt(data));
        } else if (std::strcmp(name, "BMS_RELAY") == 0) {
            st_.onBmsRelay(fsc::decode_bms_relay(data));
        } else if (std::strcmp(name, "BMS_POWER") == 0) {
            st_.onBmsPower(fsc::decode_bms_power(data));
        } else if (std::strcmp(name, "BMS_ALARM") == 0) {
            st_.onBmsAlarm(fsc::decode_bms_alarm(data));
        } else if (std::strcmp(name, "BMS_CELLV") == 0) {
            int fr = 0;
            fsc::lookupBmsId(can_id, &name, &fr);
            st_.onBmsCellV(fsc::decode_bms_cellv(data, fr));
        } else if (std::strcmp(name, "BMS_CELLT") == 0) {
            int fr = 0;
            fsc::lookupBmsId(can_id, &name, &fr);
            st_.onBmsCellT(fsc::decode_bms_cellt(data, fr));
        }
        // VCU2MCU1 为下行控制报文, 仪表盘只记录不显示
    }

    fsc::CarState &st_;
    std::vector<int> fds_;
    std::vector<std::string> errors_;
    std::thread th_;
    std::atomic<bool> running_{false};
    int motor_fix_ = 0;

public:
    CanBridge(fsc::CarState &st, int motor_fix = 0) : st_(st), motor_fix_(motor_fix) {}
};

// ─────────────────────────── 渲染工具 ────────────────────────
static SDL_Renderer *g_ren = nullptr;

static inline void setCol(const Col &c) {
    SDL_SetRenderDrawColor(g_ren, c.r, c.g, c.b, 255);
}
static inline void fillRect(int x, int y, int w, int h, const Col &c) {
    setCol(c);
    SDL_Rect r{x, y, w, h};
    SDL_RenderFillRect(g_ren, &r);
}
static inline void fillCircle(int cx, int cy, int r, const Col &c) {
    setCol(c);
    for (int dy = -r; dy <= r; ++dy) {
        int dx = (int)std::sqrt((double)(r * r - dy * dy));
        SDL_RenderDrawLine(g_ren, cx - dx, cy + dy, cx + dx, cy + dy);
    }
}
static void drawCircleOutline(int cx, int cy, int r, const Col &c) {
    setCol(c);
    for (int dy = -r; dy <= r; ++dy) {
        int dx = (int)std::sqrt((double)(r * r - dy * dy));
        SDL_RenderDrawPoint(g_ren, cx - dx, cy + dy);
        if (dx != 0) SDL_RenderDrawPoint(g_ren, cx + dx, cy + dy);
    }
}
static void drawLine(int x0, int y0, int x1, int y1, const Col &c) {
    setCol(c);
    SDL_RenderDrawLine(g_ren, x0, y0, x1, y1);
}

// ─────────── 文字 (SDL_ttf + texture 缓存) ───────────────
static std::unordered_map<std::string, TTF_Font *> g_fonts;
static TTF_Font *font(int sz, const char *path = FONT_SANS) {
    char key[128];
    std::snprintf(key, sizeof(key), "%s@%d", path, sz);
    auto it = g_fonts.find(key);
    if (it != g_fonts.end()) return it->second;
    TTF_Font *f = TTF_OpenFont(path, sz);
    g_fonts[key] = f;
    return f;
}

static std::unordered_map<std::string, SDL_Texture *> g_tex;
enum Align { A_C, A_L, A_R };

static void drawText(const char *s, int sz, const Col &c, int cx, int cy,
                     const char *path = FONT_SANS, Align al = A_C) {
    char key[512];
    std::snprintf(key, sizeof(key), "%d|%02X%02X%02X|%s", sz, c.r, c.g, c.b, s);
    SDL_Texture *tex = nullptr;
    auto it = g_tex.find(key);
    if (it == g_tex.end()) {
        SDL_Surface *surf = TTF_RenderUTF8_Blended(font(sz, path),
                            s, SDL_Color{c.r, c.g, c.b, 255});
        if (!surf) return;
        tex = SDL_CreateTextureFromSurface(g_ren, surf);
        SDL_FreeSurface(surf);
        g_tex[key] = tex;
    } else {
        tex = it->second;
    }
    int tw = 0, th = 0;
    SDL_QueryTexture(tex, nullptr, nullptr, &tw, &th);
    SDL_Rect dst;
    dst.x = (al == A_C) ? cx - tw / 2 : (al == A_L) ? cx : cx - tw;
    dst.y = cy - th / 2;
    dst.w = tw;
    dst.h = th;
    SDL_RenderCopy(g_ren, tex, nullptr, &dst);
}

// 水平/垂直进度条 (通用工具，保留备用)
[[maybe_unused]] static void hbar(int x, int y, int w, int h, double val, double vmin, double vmax,
                                  const Col &bg, const Col &fg) {
    fillRect(x, y, w, h, bg);
    double ratio = std::max(0.0, std::min(1.0, (val - vmin) / std::max(vmax - vmin, 1.0)));
    int fw = (int)(w * ratio);
    if (fw > 0) fillRect(x, y, fw, h, fg);
}
[[maybe_unused]] static void vbar(int x, int y, int w, int h, double val, double vmin, double vmax,
                                  const Col &bg, const Col &fg) {
    fillRect(x, y, w, h, bg);
    double ratio = std::max(0.0, std::min(1.0, (val - vmin) / std::max(vmax - vmin, 1.0)));
    int fh = (int)(h * ratio);
    if (fh > 0) fillRect(x, y + h - fh, w, fh, fg);
}

static const Col tempColor(double t) {
    return t < 60 ? GREEN : (t < 80 ? YELLOW : RED);
}
static const Col socColor(double s) {
    return s > 50 ? GREEN : (s > 20 ? YELLOW : RED);
}

static double g_kmh_per_rpm = 0.012;   // 转速→车速系数

// 告警横幅文本: 断连 / 任一故障位 / 报警等级 → 返回是否显示并填充文本
static bool makeAlertText(const fsc::CarSnapshot &snap, bool noData, char *buf, size_t n) {
    if (noData) {
        std::snprintf(buf, n, "NO DATA — CAN BUS LOST");
        return true;
    }
    char fl[64] = "";
    size_t len = 0;
    auto add = [&](const char *s) {
        size_t sl = std::strlen(s);
        if (len + sl + 1 < sizeof(fl)) {
            if (len) fl[len++] = ' ';
            std::memcpy(fl + len, s, sl);
            len += sl;
            fl[len] = '\0';
        }
    };
    if (snap.frs) add("RS");
    if (snap.foc) add("OC");
    if (snap.fov) add("OV");
    if (snap.faults[fsc::F12]) add("12V");
    if (snap.fuv) add("UV");
    if (snap.fop) add("OP");
    if (snap.fmt) add("MT");
    if (snap.fit) add("IT");
    if (snap.fbspd) add("BSPD");
    // ── BMS 真实告警 (科列协议) ──
    if (snap.bms_alarm.cell_ov) add("BMS OV");
    if (snap.bms_alarm.cell_uv) add("BMS UV");
    if (snap.bms_alarm.cell_ot) add("BMS OT");
    if (snap.bms_alarm.cell_ut) add("BMS UT");
    if (snap.bms_alarm.batt_ov) add("BAT OV");
    if (snap.bms_alarm.batt_uv) add("BAT UV");
    if (snap.bms_alarm.leak_oc)  add("LEAK");
    if (snap.bms_alarm.prechrg_fail) add("PRECHG FAIL");
    if (fl[0]) { std::snprintf(buf, n, "FAULT: %s", fl); return true; }
    if (snap.alarm_level > 0) { std::snprintf(buf, n, "ALARM LV%d", snap.alarm_level); return true; }
    if (snap.bms_alarm_level > 0) { std::snprintf(buf, n, "BMS ALARM LV%d", snap.bms_alarm_level); return true; }
    return false;
}

// ══════════════════════════════════════════════════════════════
//  组件 — 与 dashboard.py v23 完全一致
// ══════════════════════════════════════════════════════════════
// 顶部: BAT/INV 温度条顶左右角 + 中间 3 状态灯
static void drawTopBar(const fsc::CarSnapshot &d) {
    const int bar_h = 30, bar_w = 500, by = 14;
    char tmp[32];

    // BAT 左上角 (x=0)
    Col tc = tempColor(d.mtr_temp);
    fillRect(0, by, bar_w, bar_h, DARK);
    fillRect(0, by, (int)(bar_w * std::min(1.0, d.mtr_temp / 120.0)), bar_h, tc);
    std::snprintf(tmp, sizeof(tmp), "BAT  %d C", (int)d.mtr_temp);
    drawText(tmp, 26, WHITE, 10, by + bar_h + 14, FONT_SANS, A_L);

    // INV 右上角 (x=W-bar_w)
    Col tc2 = tempColor(d.mcu_temp);
    fillRect(W - bar_w, by, bar_w, bar_h, DARK);
    fillRect(W - bar_w, by, (int)(bar_w * std::min(1.0, d.mcu_temp / 120.0)), bar_h, tc2);
    std::snprintf(tmp, sizeof(tmp), "INV  %d C", (int)d.mcu_temp);
    drawText(tmp, 26, WHITE, W - bar_w + bar_w - 10, by + bar_h + 14, FONT_SANS, A_R);

    // 状态灯 (居中)
    struct { const char *lbl; bool on; Col c; } stats[] = {
        {"HV READY", d.hv_ready, GREEN}, {"MCU RDY", d.mcu_rdy, GREEN},
        {"PRECHG", d.prchg, CYAN}};
    const int sw_ = 420, sx0 = (W - sw_) / 2;
    for (int i = 0; i < 3; ++i) {
        int sx = sx0 + i * (sw_ / 3) + sw_ / 6;
        fillCircle(sx, by + 10, 8, stats[i].on ? stats[i].c : DARK);
        if (stats[i].on) drawCircleOutline(sx, by + 10, 8, WHITE);
        drawText(stats[i].lbl, 20, stats[i].on ? WHITE : GRAY, sx, by + bar_h + 8);
    }
}

// 左侧 RPM 纵置条: 0~4k, 顶部红线区
static void drawRPMGauge(const SDL_Rect &r, const fsc::CarSnapshot &d) {
    fillRect(r.x, r.y, r.w, r.h, DARK);
    fillRect(r.x, r.y, r.w, 3, GREEN);
    char tmp[32];
    std::snprintf(tmp, sizeof(tmp), "%d", (int)std::fabs(d.speed_rpm));
    drawText(tmp, 34, WHITE, r.x + r.w / 2, r.y + 30, FONT_MONO);
    drawText("RPM", 20, GRAY, r.x + r.w / 2, r.y + 65);

    int bx = r.x + 10, by = r.y + 95, bw = r.w - 20, bh = r.h - 130;
    const double MAX_RPM = 4000.0;
    double ratio = std::min(1.0, std::fabs(d.speed_rpm) / MAX_RPM);
    // 红线区 (顶部 10%, 即 3.6k 以上)
    int red_y = by + (int)(bh * 0.90);
    fillRect(bx, red_y, bw, by + bh - red_y, DRED);
    Col ac = ratio < 0.9 ? GREEN : RED;
    fillRect(bx, by, bw, bh, DARK);
    int fh = (int)(bh * ratio);
    if (fh > 0) fillRect(bx, by + bh - fh, bw, fh, ac);
    drawText("4k", 12, GRAY, r.x + r.w / 2, by - 4, FONT_MONO);
    drawText("0", 12, GRAY, r.x + r.w / 2, by + bh + 14, FONT_MONO);
}

// 蓝色能量条 (LVGL 风格: 暗底 + 蓝填充 + 黄标记线)
// 预留: 有能量数据时 蓝填充=本圈能耗进度, 黄线=推荐每圈能耗位置
static void drawEnergyBar(const SDL_Rect &r, const fsc::CarSnapshot &d) {
    fillRect(r.x, r.y, r.w, r.h, DARK);
    double fill = 0.55, ideal = 0.50;              // v23 默认静态样式
    if (d.energy.active && d.energy.rec_kwh > 0) {
        fill = std::max(0.0, std::min(1.0, d.energy.lap_pct / 100.0));
        ideal = 0.80;                              // 推荐线位置 (占位, 可按 UI 调)
    }
    int bar_h = (int)(r.h * fill);
    if (bar_h > 0) fillRect(r.x, r.y + r.h - bar_h, r.w, bar_h, CYAN);
    int my = r.y + r.h - (int)(r.h * ideal) - 2;
    fillRect(r.x, my, r.w, 4, YELLOW);
}

// 中央白色速度框: 计时 + 赛段 + 大速度 + 75/25 功率条 + G力球
static void drawSpeedBox(const SDL_Rect &r, const fsc::CarSnapshot &d) {
    int cx = r.x + r.w / 2;
    // 白框
    fillRect(r.x, r.y, r.w, r.h, WHITE);
    fillRect(r.x, r.y, r.w, 5, ORANGE);
    fillRect(r.x, r.y, 5, r.h, {0x00, 0x00, 0x00});
    fillRect(r.x + r.w - 5, r.y, 5, r.h, {0x00, 0x00, 0x00});

    char tmp[32];
    // 大计时器
    std::snprintf(tmp, sizeof(tmp), "%02d:%02d.%03d",
                  (int)(d.lap / 60), (int)d.lap % 60, (int)((d.lap - (int)d.lap) * 1000));
    drawText(tmp, 72, {0x00, 0x00, 0x00}, cx, r.y + 45, FONT_MONO);

    // 3 赛段色块
    int sh = 28, sw_ = 150, sg = 6;
    int st = sw_ * 3 + sg * 2;
    int sx_ = r.x + (r.w - st) / 2, sy_ = r.y + 80;
    double secs[3] = {d.sector1, d.sector2, d.sector3};
    bool ok[3] = {d.s1_ok, d.s2_ok, d.s3_ok};
    for (int i = 0; i < 3; ++i) {
        int sxx = sx_ + i * (sw_ + sg);
        Col col = ok[i] ? SECT_P : SECT_Y;
        fillRect(sxx, sy_, sw_, sh, col);
        std::snprintf(tmp, sizeof(tmp), "S%d  %.2f", i + 1, secs[i]);
        drawText(tmp, 20, {0x00, 0x00, 0x00}, sxx + sw_ / 2, sy_ + sh / 2, FONT_MONO);
    }

    // 大速度 (中间层已算好 speed_kmh)
    int spd_cy = r.y + r.h / 2 + 30;
    std::snprintf(tmp, sizeof(tmp), "%d", (int)d.speed_kmh);
    drawText(tmp, 200, {0x00, 0x00, 0x00}, cx, spd_cy - 30, FONT_MONO);
    drawText("km/h", 30, GRAY, cx, spd_cy + 80);

    // 功率条: 底部 75% 输出(LIME) + 顶部 25% 制动(RED), 分隔线
    int pad = 18, pbw = 38, pbh = r.h - pad * 2, pby = r.y + pad;
    int split_y = pby + (int)(pbh * 0.75);
    double out_pct = 0.50, brk_pct = 0.0;
    for (int pdx : {r.x + pad, r.x + r.w - pbw - pad}) {
        fillRect(pdx, pby, pbw, pbh, DARK);
        int out_h = (int)(pbh * 0.75);
        int fh_out = (int)(out_h * out_pct / 0.75);
        if (fh_out > 0) fillRect(pdx, pby + out_h - fh_out, pbw, fh_out, LIME);
        int brk_h = (int)(pbh * 0.25);
        int fh_brk = (int)(brk_h * brk_pct / 0.25);
        if (fh_brk > 0) fillRect(pdx, pby, pbw, fh_brk, RED);
        drawLine(pdx, split_y, pdx + pbw, split_y, GRAY);
    }

    // G-力球
    int gs = 140, gcx = cx, gcy = r.y + r.h - gs / 2 - 30;
    int gx = gcx - gs / 2, gy = gcy - gs / 2;
    fillCircle(gcx, gcy, gs / 2, {0xD0, 0xD0, 0xD0});
    drawCircleOutline(gcx, gcy, gs / 2, GRAY);
    drawLine(gx, gcy, gx + gs, gcy, GRAY);
    drawLine(gcx, gy, gcx, gy + gs, GRAY);
    drawCircleOutline(gcx, gcy, gs / 4, GRAY);
    int mo = gs / 2 - 16;
    int bx2 = gcx + (int)(d.gx * mo), by2 = gcy + (int)(d.gy * mo);
    bx2 = std::max(gcx - mo, std::min(gcx + mo, bx2));
    by2 = std::max(gcy - mo, std::min(gcy + mo, by2));
    fillCircle(bx2, by2, 12, RED);
    drawCircleOutline(bx2, by2, 12, WHITE);
    std::snprintf(tmp, sizeof(tmp), "%.1fg", std::sqrt(d.gx * d.gx + d.gy * d.gy));
    drawText(tmp, 20, GRAY, gcx, gcy + gs / 2 + 16, FONT_MONO);
}

// 右侧信息面板: VOLTS / AMPS / POWER / BRAKE
static void drawInfoPanel(const SDL_Rect &r, const fsc::CarSnapshot &d) {
    fillRect(r.x, r.y, r.w, r.h, DARK);
    fillRect(r.x, r.y, r.w, 3, GREEN);
    struct Item { const char *lbl; char val[32]; char unit[8]; Col c; };
    Item items[4];
    std::snprintf(items[0].val, 32, "%d", (int)d.vdc);
    std::snprintf(items[0].unit, 8, "V");  items[0].lbl = "VOLTS"; items[0].c = CYAN;
    std::snprintf(items[1].val, 32, "%d", (int)std::fabs(d.idc));
    std::snprintf(items[1].unit, 8, "A");  items[1].lbl = "AMPS";  items[1].c = GREEN;
    std::snprintf(items[2].val, 32, "%.1f", std::fabs(d.vdc * d.idc / 1000.0));
    std::snprintf(items[2].unit, 8, "kW"); items[2].lbl = "POWER"; items[2].c = WHITE;
    std::snprintf(items[3].val, 32, "%d", (int)d.brake_pressure);
    std::snprintf(items[3].unit, 8, "bar");items[3].lbl = "BRAKE"; items[3].c = RED;
    int ih = r.h / 4;
    for (int i = 0; i < 4; ++i) {
        int iy = r.y + i * ih + ih / 2;
        drawText(items[i].val, 60, items[i].c, r.x + r.w / 2 - 10, iy - 16, FONT_MONO);
        drawText(items[i].unit, 26, items[i].c, r.x + r.w / 2 + 80, iy - 16, FONT_MONO, A_L);
        drawText(items[i].lbl, 26, GRAY, r.x + r.w / 2, iy + 34);
        if (i < 3) drawLine(r.x + 20, iy + ih / 2, r.x + r.w - 20, iy + ih / 2, {0x40, 0x40, 0x40});
    }
}

// 故障灯条 (含 BSPD)
static void drawFaultBar(const SDL_Rect &r, const fsc::CarSnapshot &d) {
    struct { const char *lbl; bool on; } flts[] = {
        {"OC", d.foc}, {"OV", d.fov}, {"UV", d.fuv}, {"OP", d.fop},
        {"MT", d.fmt}, {"IT", d.fit}, {"RS", d.frs}, {"BSPD", d.fbspd}};
    int n = 8, iw = r.w / n;
    for (int i = 0; i < n; ++i) {
        int cx = r.x + i * iw + iw / 2;
        if (flts[i].on) fillRect(r.x + i * iw + 2, r.y + 2, iw - 4, r.h - 4, DRED);
        Col c = flts[i].on ? RED : DARK;
        fillCircle(cx, r.y + r.h / 2 - 5, 12, c);
        if (flts[i].on) fillCircle(cx, r.y + r.h / 2 - 5, 24, Col{0x60, 0x00, 0x00});
        drawText(flts[i].lbl, 20, flts[i].on ? RED : GRAY, cx, r.y + r.h / 2 + 20);
    }
}

// 底部 SOC 双条 (从外向内对称) + BMS 状态摘要
static void drawSOCBar(const SDL_Rect &r, const fsc::CarSnapshot &d) {
    drawLine(0, r.y, W, r.y, ORANGE);
    Col sc = socColor(d.soc);
    int bar_h = 28, bar_y = r.y + 2;
    int max_bw = W / 2 - 160;
    int bw = (int)(max_bw * d.soc / 100.0);
    fillRect(0, bar_y, max_bw, bar_h, DARK);
    if (bw > 0) fillRect(0, bar_y, bw, bar_h, sc);
    fillRect(W - max_bw, bar_y, max_bw, bar_h, DARK);
    if (bw > 0) fillRect(W - bw, bar_y, bw, bar_h, sc);
    char tmp[32];
    std::snprintf(tmp, sizeof(tmp), "%d%%", (int)d.soc);
    drawText(tmp, 36, sc, W / 2, r.y + 20, FONT_MONO);

    // BMS 摘要: 总压 / 总流 / 最高温度 / 状态 (科列真实协议)
    static const char *ST_NAMES[] = {"?", "SLEEP", "PWRUP", "STBY", "PRECHG",
                                     "RUN", "SHUTDN", "ERROR"};
    const char *st = (d.bms_state >= 1 && d.bms_state <= 7)
                         ? ST_NAMES[d.bms_state] : "?";
    Col stc = (d.bms_state == 7) ? RED : (d.bms_alarm_level > 0 ? YELLOW : GREEN);
    std::snprintf(tmp, sizeof(tmp), "%d.%dV  %dA", (int)d.pack_voltage,
                  (int)(d.pack_voltage * 10) % 10, (int)std::fabs(d.pack_current));
    drawText(tmp, 24, WHITE, 20, r.y + 44, FONT_MONO, A_L);
    std::snprintf(tmp, sizeof(tmp), "T %d/%d C", (int)d.bms_max_temp, (int)d.bms_min_temp);
    drawText(tmp, 24, WHITE, W - 20, r.y + 44, FONT_MONO, A_R);
    std::snprintf(tmp, sizeof(tmp), "BMS %s LV%d", st, d.bms_alarm_level);
    drawText(tmp, 24, stc, W / 2, r.y + 44, FONT_MONO);
}

// ─────────────────────────── 主程序 ──────────────────────────
static void usage(const char *argv0) {
    std::printf(
        "FS Dashboard (C++/SDL2) — 用法:\n"
        "  %s                        DEMO 模式\n"
        "  %s --can                  CAN 实时模式 (监听 can0)\n"
        "  %s --can --channel can0  指定通道 (逗号分隔)\n"
        "  %s --can --motor 1       固定电机 1~4 (默认 0=自动)\n"
        "  %s --kmh-per-rpm 0.012   转速→车速系数 (上车前标定)\n"
        "  %s --fullscreen          全屏 (或运行后按 F11)\n"
        "  %s --demo                强制 DEMO\n",
        argv0, argv0, argv0, argv0, argv0, argv0, argv0);
}

#include "endurance_ui.h"

int main(int argc, char **argv) {
    bool use_can = false, fullscreen = false, force_demo = false;
    std::vector<std::string> channels = {"can0"};
    int motor = 0;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--can") use_can = true;
        else if (a == "--fullscreen") fullscreen = true;
        else if (a == "--demo") force_demo = true;
        else if (a == "--help" || a == "-h") { usage(argv[0]); return 0; }
        else if (a == "--channel" && i + 1 < argc) {
            channels.clear();
            char *p = strtok(argv[++i], ",");
            while (p) { channels.emplace_back(p); p = strtok(nullptr, ","); }
        } else if (a == "--motor" && i + 1 < argc) motor = atoi(argv[++i]);
        else if (a == "--kmh-per-rpm" && i + 1 < argc) g_kmh_per_rpm = atof(argv[++i]);
        else { std::fprintf(stderr, "未知参数: %s\n", a.c_str()); usage(argv[0]); return 1; }
    }

    if (SDL_Init(SDL_INIT_VIDEO) < 0) {
        std::fprintf(stderr, "SDL_Init 失败: %s\n", SDL_GetError());
        return 1;
    }
    if (TTF_Init() < 0) {
        std::fprintf(stderr, "TTF_Init 失败: %s\n", TTF_GetError());
        return 1;
    }
    SDL_Window *win = SDL_CreateWindow("FS Dashboard",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, W, H,
        (fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0));
    if (!win) { std::fprintf(stderr, "SDL_CreateWindow 失败: %s\n", SDL_GetError()); return 1; }
    g_ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    if (!g_ren) g_ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);  // 无 GPU 回退
    if (!g_ren) { std::fprintf(stderr, "SDL_CreateRenderer 失败: %s\n", SDL_GetError()); return 1; }
    // 固定 1920x1080 逻辑分辨率: 渲染始终按设计坐标绘制, SDL 自动缩放到
    // 实际窗口/全屏大小 (非 16:9 屏幕留黑边不变形, 解决"不全屏幕"问题)
    SDL_RenderSetLogicalSize(g_ren, W, H);

    fsc::CarState carState;
    carState.setKmhPerRpm(g_kmh_per_rpm);
    carState.setActiveMotor(motor);
    std::unique_ptr<CanBridge> bridge;
    bool demo = true;
    if (use_can && !force_demo) {
        bridge = std::make_unique<CanBridge>(carState, motor);
        if (!bridge->open(channels)) {
            std::printf("[CAN] 启动失败 → 回退 DEMO:\n");
            for (const auto &e : bridge->errors()) std::printf("  %s\n", e.c_str());
            std::fflush(stdout);
            bridge.reset();
            demo = false;
        } else {
            bridge->start();
            demo = false;
            std::printf("[CAN] 监听 %s, 电机: %s\n",
                        channels[0].c_str(),
                        motor ? (std::to_string(motor)).c_str() : "自动(最新活跃)");
            for (const auto &e : bridge->errors()) std::printf("[CAN] 警告: %s\n", e.c_str());
            std::fflush(stdout);
        }
    }

    // ── 布局 (与 Python 版 v23 完全一致) ──
    const int G = 14, TOP = 88, BOT = 140, panel_w = 180;
    const int cy = TOP + G;
    const int ch = H - TOP - BOT - G * 2;
    const int cx0 = panel_w + G;
    const int cw = W - panel_w * 2 - G * 2;
    const int rpm_w = (int)(cw * 0.22), eng_w = (int)(cw * 0.06),
              info_w = (int)(cw * 0.22);
    const int box_w = cw - rpm_w - eng_w * 2 - info_w - G * 4;
    int p = cx0;
    SDL_Rect rpm_r{p, cy, rpm_w, ch};        p += rpm_w + G;
    SDL_Rect engL_r{p, cy, eng_w, ch};       p += eng_w + G;
    SDL_Rect spd_r{p, cy, box_w, ch};        p += box_w + G;
    SDL_Rect engR_r{p, cy, eng_w, ch};       p += eng_w + G;
    SDL_Rect inf_r{p, cy, info_w, ch};
    SDL_Rect fault_r{panel_w + G, H - BOT + G - 14, W - panel_w * 2 - G * 2, 50};
    SDL_Rect soc_r{0, H - 68, W, 68};

    double sim_t = 0.0;
    bool running = true;
    int frame = 0;
    Uint32 last = SDL_GetTicks();
    std::printf("FS Dashboard 运行中 (空格=DEMO/LIVE, F11=全屏切换, ESC=退出)\n");

    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) running = false;
            else if (e.type == SDL_KEYDOWN) {
                if (e.key.keysym.sym == SDLK_ESCAPE) running = false;
                else if (e.key.keysym.sym == SDLK_SPACE && !use_can) demo = !demo;
                else if (e.key.keysym.sym == SDLK_F11) {
                    // F11 实时切换 全屏/窗口
                    Uint32 flags = SDL_GetWindowFlags(win);
                    if (flags & SDL_WINDOW_FULLSCREEN_DESKTOP)
                        SDL_SetWindowFullscreen(win, 0);
                    else
                        SDL_SetWindowFullscreen(win, SDL_WINDOW_FULLSCREEN_DESKTOP);
                }
            }
        }

        // ── 更新数据 (DEMO 也走中间层, 复用同一套处理/诊断逻辑) ──
        if (demo) {
            sim_t += 1.0 / FPS;
            double t = sim_t;
            double sp = std::min(130.0, std::max(0.0, 130 * (1 - std::exp(-t * 0.10))
                                + 20 * std::sin(t * 0.22)));
            double torq = std::max(200.0, 700 - 400 * std::exp(-t * 0.20)
                                  + 100 * std::sin(t * 0.10));

            fsc::McuStatus s;
            s.motor = 1;
            s.speed_rpm = sp / g_kmh_per_rpm;
            s.torque_permil = (int)torq;
            s.mode = 1;
            s.mcu_ready = t > 0.3;
            s.precharge = t > 0.6;
            s.selfcheck = true;
            s.error_level = 0;
            s.faults[fsc::FOC] = std::fabs(std::sin(t * 0.7)) < 0.008;
            carState.onMcuStatus(1, s);

            fsc::McuAnalog a;
            a.motor = 1;
            a.mcu_temp = std::min(90.0, 50 + t * 0.30 + 8 * std::sin(t * 0.05));
            a.motor_temp = std::min(95.0, 35 + t * 0.35 + 10 * std::sin(t * 0.04));
            a.voltage = 355 + 15 * std::cos(t * 0.07) - (torq / 1000) * 25;
            a.dc_current = torq * 0.10 + 15 * std::sin(t * 0.30);
            a.ac_current = a.dc_current * 0.9;
            carState.onMcuAnalog(1, a);

            carState.setSoc(std::max(8.0, 90 - t * 0.10));
            carState.setAux(t, 0.30 * std::sin(t * 0.30), -0.08 * std::sin(t * 0.22));
            carState.setSectors(t * 0.3, t * 0.35, t * 0.25,
                                ((int)t % 7) < 3, ((int)t % 5) < 2, ((int)t % 6) < 2);
            carState.setBrake(20 + 15 * std::fabs(std::sin(t * 0.45)));
        }

        // ── 渲染: 只读快照 ──
        fsc::CarSnapshot snap = carState.snapshot();
        SDL_SetRenderDrawColor(g_ren, 0, 0, 0, 255);
        SDL_RenderClear(g_ren);

        drawMayaDashboard(snap, demo, bridge ? carState.rxRate() : 0.0);


        // 快照 (验证渲染)
        if (frame == 3) {
            SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, W, H, 32, SDL_PIXELFORMAT_RGBA32);
            if (surf) {
                SDL_RenderReadPixels(g_ren, nullptr, SDL_PIXELFORMAT_RGBA32,
                                     surf->pixels, surf->pitch);
                SDL_SaveBMP(surf, "dashboard_snapshot.bmp");
                SDL_FreeSurface(surf);
                std::printf("[SNAPSHOT] dashboard_snapshot.bmp\n");
            }
        }

        // 帧率控制
        SDL_RenderPresent(g_ren);
        Uint32 now_ms = SDL_GetTicks();
        Uint32 want = last + 1000 / FPS;
        if (now_ms < want) SDL_Delay(want - now_ms);
        last = SDL_GetTicks();
        frame++;
    }

    if (bridge) bridge->stop();
    SDL_DestroyRenderer(g_ren);
    SDL_DestroyWindow(win);
    TTF_Quit();
    SDL_Quit();
    return 0;
}

