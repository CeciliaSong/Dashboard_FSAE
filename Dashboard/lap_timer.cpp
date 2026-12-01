// FS Dashboard — 基于 GPS 的自动记圈器 (Lap Timer)
// ==================================================
// 读取 SIM7600CE 4G HAT 的 GPS NMEA 数据, 自动检测车辆穿过"起点线"记圈:
//
//   GPS 源 (两种, 推荐 NMEA):
//     1. USB 连接 → /dev/ttyUSB1 直接输出 NMEA 句子 (默认, 自动 1Hz)
//     2. GPIO 串口 → /dev/ttyAMA0 (Pi5) / /dev/ttyS0 (Pi3) + AT+CGPS 开启
//
//   记圈原理: 用"起点线"(赛道两侧两个 GPS 点) 的叉积符号判断车辆
//   从一侧穿到另一侧 → 记一圈。赛道范围内平面近似误差可忽略。
//
// 用法:
//   ./lap_timer                                  # 默认 /dev/ttyUSB1
//   ./lap_timer --port /dev/ttyAMA0              # 指定 GPS 串口
//   ./lap_timer --lat1 30.123 --lon1 114.456 --lat2 30.124 --lon2 114.457
//   ./lap_timer --sim                            # 内置模拟轨迹测试 (无需 GPS)
//
// 交互 (无 --lat/--lon 参数时):
//   S  将当前 GPS 位置设为起点线 1 号点
//   E  设为起点线 2 号点 (两点确定起点线, 过线即记圈)
//   R  重置圈数与计时
//   Q  退出
//
// 输出: 终端实时圈时 + 可选 CSV 日志 (--log) + 状态文件 (--status, 供仪表盘读)
// 编译: make lap_timer
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>

#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>

// ─────────────────────────── 地理/几何工具 ───────────────────────────
static const double M_PI2 = 3.14159265358979323846;
static const double DEG2RAD = M_PI2 / 180.0;
// 平面近似: 米 → 经纬度增量 (赛道小范围内足够)
static inline double mToLat(double m) { return m / 111000.0; }
static inline double mToLon(double m, double lat) {
    return m / (111000.0 * std::cos(lat * DEG2RAD));
}
// 平面米制投影 (以 lat0,lon0 为原点) — 记圈判定用米制坐标更准确
struct Pt { double x, y; };
static Pt toXY(double lat, double lon, double lat0, double lon0) {
    return {(lon - lon0) * 111000.0 * std::cos(lat0 * DEG2RAD),
            (lat - lat0) * 111000.0};
}

// ─────────────────────────── 数据结构 ───────────────────────────
struct Fix {
    bool valid = false;
    double lat = 0, lon = 0;
    double speed_kph = 0;
    int quality = 0;          // 0=无效, 1=GPS, 2=DGPS
};

struct StartLine {
    double lat1 = 0, lon1 = 0, lat2 = 0, lon2 = 0;
    bool set = false;
};

// ─────────────────────────── NMEA 解析 ───────────────────────────
// $GPRMC: 时间,状态,纬度,N,经度,E,速度(节),...
static bool parseRMC(const char *line, Fix &f) {
    if (strncmp(line, "$GPRMC", 6) != 0) return false;
    char lat_ns = 'N', lon_ew = 'E', status = 'V';
    double lat_ddmm = 0, lon_ddmm = 0, knots = 0;
    int n = sscanf(line, "$GPRMC,%*[^,],%c,%lf,%c,%lf,%c,%lf",
                   &status, &lat_ddmm, &lat_ns, &lon_ddmm, &lon_ew, &knots);
    if (n < 6 || status != 'A') { f.valid = false; return true; }
    if (lat_ns == 'S') lat_ddmm = -lat_ddmm;
    if (lon_ew == 'W') lon_ddmm = -lon_ddmm;
    // ddmm.mmmm → 度
    double lat_deg = (int)(lat_ddmm / 100);
    double lat_min = lat_ddmm - lat_deg * 100;
    double lon_deg = (int)(lon_ddmm / 100);
    double lon_min = lon_ddmm - lon_deg * 100;
    f.lat = lat_deg + lat_min / 60.0;
    f.lon = lon_deg + lon_min / 60.0;
    f.speed_kph = knots * 1.852;
    f.quality = 1;
    f.valid = true;
    return true;
}

// $GPGGA: 时间,纬度,N,经度,E,质量,...
static bool parseGGA(const char *line, Fix &f) {
    if (strncmp(line, "$GPGGA", 6) != 0) return false;
    char lat_ns = 'N', lon_ew = 'E';
    double lat_ddmm = 0, lon_ddmm = 0;
    int quality = 0;
    int n = sscanf(line, "$GPGGA,%*[^,],%lf,%c,%lf,%c,%d",
                   &lat_ddmm, &lat_ns, &lon_ddmm, &lon_ew, &quality);
    if (n < 5 || quality == 0) { f.valid = false; return true; }
    if (lat_ns == 'S') lat_ddmm = -lat_ddmm;
    if (lon_ew == 'W') lon_ddmm = -lon_ddmm;
    double lat_deg = (int)(lat_ddmm / 100), lat_min = lat_ddmm - lat_deg * 100;
    double lon_deg = (int)(lon_ddmm / 100), lon_min = lon_ddmm - lon_deg * 100;
    f.lat = lat_deg + lat_min / 60.0;
    f.lon = lon_deg + lon_min / 60.0;
    f.quality = quality;
    f.valid = true;
    return true;
}

// ─────────────────────────── 记圈核心 ───────────────────────────
class LapTimer {
public:
    int    lap_count = 0;
    double current_lap_s = 0;    // 本圈已跑时间
    double last_lap_s = 0;
    double best_lap_s = 0;
    double total_s = 0;
    int    lap_points = 0;       // 起点线已设点数 (交互用)

    StartLine start;             // 起点线 (两个端点)

    void setStartLine(double lat1, double lon1, double lat2, double lon2) {
        start.lat1 = lat1; start.lon1 = lon1;
        start.lat2 = lat2; start.lon2 = lon2;
        start.set = true;
        have_cross_ = false;
    }

    // 车辆相对起点线的侧向符号 (平面米制叉积): 正 = 线的一侧
    double crossSign(double lat, double lon) const {
        Pt a = toXY(start.lat1, start.lon1, start.lat1, start.lon1);
        Pt b = toXY(start.lat2, start.lon2, start.lat1, start.lon1);
        Pt p = toXY(lat, lon, start.lat1, start.lon1);
        double abx = b.x - a.x, aby = b.y - a.y;
        double apx = p.x - a.x, apy = p.y - a.y;
        return abx * apy - aby * apx;
    }

    // 每收到一个有效 GPS fix 调用一次 (mono 为单调时钟秒)
    void onFix(const Fix &f, double mono) {
        if (!start.set || !f.valid) return;
        // 平面米制坐标
        Pt a = toXY(start.lat1, start.lon1, start.lat1, start.lon1);
        Pt b = toXY(start.lat2, start.lon2, start.lat1, start.lon1);
        Pt p = toXY(f.lat, f.lon, start.lat1, start.lon1);
        double abx = b.x - a.x, aby = b.y - a.y;
        double apx = p.x - a.x, apy = p.y - a.y;
        double c = abx * apy - aby * apx;              // 侧向叉积
        double ab2 = abx * abx + aby * aby;
        if (ab2 < 1e-9) return;

        if (!have_cross_) {
            have_cross_ = true;
            cross_prev_ = c;
            if (lap_count == 0) lap_start_ = mono;
            return;
        }

        // 异号 = 穿过起点线所在直线
        if (cross_prev_ * c < 0) {
            double since = mono - last_cross_;
            last_cross_ = mono;
            // 垂足参数 t∈[0,1]: 必须落在起点线线段范围内 (赛道横截面)
            double t = (abx * apx + aby * apy) / ab2;
            // 垂距 (米): 车辆必须贴近起点线 (防 GPS 漂移远处误触发)
            double dist = std::fabs(c) / std::sqrt(ab2);
            if (since < 5.0 || dist > 20.0 || t < 0.0 || t > 1.0) {
                cross_prev_ = c;
                return;
            }
            double lap = mono - lap_start_;
            lap_count++;
            last_lap_s = lap;
            total_s += lap;
            if (best_lap_s == 0 || lap < best_lap_s) best_lap_s = lap;
            lap_start_ = mono;
            printf("=== LAP %d: %.2fs%s ===\n",
                   lap_count, lap,
                   (best_lap_s == lap) ? " (BEST)" : "");
            fflush(stdout);
        }
        cross_prev_ = c;
    }

    // 实时状态 (每秒调用刷新)
    void tick(double mono) {
        if (start.set && lap_count >= 0)
            current_lap_s = mono - lap_start_;
    }

    void reset() {
        lap_count = 0; last_lap_s = 0; best_lap_s = 0; total_s = 0;
        have_cross_ = false;
        last_cross_ = -1e9;
    }

private:
    bool have_cross_ = false;
    double cross_prev_ = 0;
    double last_cross_ = -1e9;
    double lap_start_ = 0;
};

// ─────────────────────────── 状态文件 (供仪表盘/外部读) ───────────────────────────
static void writeStatus(FILE *st, const LapTimer &lt) {
    if (!st) return;
    rewind(st);
    fprintf(st, "lap_count=%d\ncurrent=%.2f\nlast=%.2f\nbest=%.2f\ntotal=%.2f\n",
            lt.lap_count, lt.current_lap_s, lt.last_lap_s, lt.best_lap_s, lt.total_s);
    fflush(st);
}

static void logLap(FILE *logf, const LapTimer &lt) {
    if (!logf) return;
    char ts[32];
    time_t t = time(nullptr);
    strftime(ts, sizeof(ts), "%H:%M:%S", localtime(&t));
    fprintf(logf, "%s,%d,%.2f,%.2f\n", ts, lt.lap_count, lt.last_lap_s, lt.best_lap_s);
    fflush(logf);
}

// ─────────────────────────── 串口打开 (raw) ───────────────────────────
static int openSerial(const char *port, int baud) {
    int fd = open(port, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) return -1;
    struct termios tio;
    tcgetattr(fd, &tio);
    cfmakeraw(&tio);
    speed_t sp = (baud == 9600) ? B9600 : (baud == 57600) ? B57600 : B115200;
    cfsetispeed(&tio, sp);
    cfsetospeed(&tio, sp);
    tio.c_cc[VMIN] = 0;
    tio.c_cc[VTIME] = 1;
    tcsetattr(fd, TCSANOW, &tio);
    return fd;
}

// ─────────────────────────── 模拟模式 (无需 GPS 自测) ───────────────────────────
// 圆赛道: 半径 50m, 速度 15m/s (~54km/h), 一圈 ~20.9s
// 起点线 = 半径方向 (圆心→外圈 x 正方向), 车辆每圈只穿过它一次
static void simulate(LapTimer &lt, FILE *st, FILE *logf) {
    const double R = 50.0, v = 15.0, dt = 0.1;
    // 起点线: A=圆心, B=外圈 (x 正方向)
    lt.setStartLine(mToLat(0.0), mToLon(0.0, 0.0),
                    mToLat(0.0), mToLon(R, 0.0));
    double theta = 0.1;           // 刚过起点线 (逆时针), 保证每圈都完整
    double mono = 0;
    int ticks = 0;
    printf("[SIM] 圆赛道 R=50m, v=54km/h, 一圈≈20.9s, 跑 2 圈\n");
    while (lt.lap_count < 2) {
        // 逆时针绕圈: x = R cosθ, y = R sinθ
        double y = R * std::sin(theta);
        double x = R * std::cos(theta);
        Fix f;
        f.valid = true;
        f.lat = mToLat(y);
        f.lon = mToLon(x, 0.0);
        f.speed_kph = v * 3.6;
        mono += dt;
        lt.onFix(f, mono);
        lt.tick(mono);
        if (++ticks % 10 == 0) {
            writeStatus(st, lt);
            printf("\r[LAP %d] run %.1fs  speed %.0fkm/h  (%.0f,%.0f)m   ",
                   lt.lap_count, lt.current_lap_s, f.speed_kph, x, y);
            fflush(stdout);
        }
        theta += (v / R) * dt;
        if (theta > M_PI2 * 2) theta -= M_PI2 * 2;
    }
    writeStatus(st, lt);
    logLap(logf, lt);
    printf("\n[SIM] 完成 2 圈。圈数=%d 最后=%.2fs 最快=%.2fs\n",
           lt.lap_count, lt.last_lap_s, lt.best_lap_s);
}

// ─────────────────────────── 主程序 ───────────────────────────
static void usage(const char *a0) {
    printf(
        "FS Dashboard — GPS 自动记圈器\n"
        "用法: %s [选项]\n"
        "  --port /dev/ttyUSB1    GPS 串口 (默认 ttyUSB1; GPIO 串口用 ttyAMA0/ttyS0)\n"
        "  --baud 115200          波特率 (默认 115200)\n"
        "  --lat1/--lon1/--lat2/--lon2 <v>   直接指定起点线两端点\n"
        "  --log <file.csv>       每圈写入 CSV\n"
        "  --status <file>        状态文件 (默认 /tmp/lap_status.txt, 供仪表盘读)\n"
        "  --sim                  内置模拟轨迹自测 (无需 GPS)\n"
        "  --nmea-test            用内置真实 NMEA 句子验证解析\n"
        "交互: S/E 设起点线两端点, R 重置, Q 退出\n", a0);
}

int main(int argc, char **argv) {
    std::string port = "/dev/ttyUSB1";
    int baud = 115200;
    std::string logPath, statusPath = "/tmp/lap_status.txt";
    bool haveLine = false;
    double l1=0,o1=0,l2=0,o2=0;
    bool sim = false, nmeaTest = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return (i + 1 < argc) ? argv[++i] : ""; };
        if (a == "--port") port = next();
        else if (a == "--baud") baud = atoi(next().c_str());
        else if (a == "--lat1") { l1 = atof(next().c_str()); haveLine = true; }
        else if (a == "--lon1") { o1 = atof(next().c_str()); }
        else if (a == "--lat2") { l2 = atof(next().c_str()); }
        else if (a == "--lon2") { o2 = atof(next().c_str()); }
        else if (a == "--log") logPath = next();
        else if (a == "--status") statusPath = next();
        else if (a == "--sim") sim = true;
        else if (a == "--nmea-test") nmeaTest = true;
        else if (a == "--help" || a == "-h") { usage(argv[0]); return 0; }
        else { fprintf(stderr, "未知参数: %s\n", a.c_str()); return 1; }
    }

    // NMEA 解析自测 (真实格式句子)
    if (nmeaTest) {
        const char *lines[] = {
            "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A",
            "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47",
            "$GPRMC,123520,V,0000.000,N,00000.000,E,0.0,0.0,230394,,*1F",
        };
        for (auto ln : lines) {
            Fix f;
            bool ok = parseRMC(ln, f) || parseGGA(ln, f);
            if (ok && f.valid)
                printf("OK   %s\n  -> lat=%.6f lon=%.6f speed=%.1fkm/h q=%d\n",
                       ln, f.lat, f.lon, f.speed_kph, f.quality);
            else
                printf("INV  %s\n  -> 无效定位\n", ln);
        }
        return 0;
    }

    FILE *logf = logPath.empty() ? nullptr : fopen(logPath.c_str(), "a");
    FILE *st = statusPath.empty() ? nullptr : fopen(statusPath.c_str(), "w");
    if (logPath.empty() && statusPath.empty())
        st = fopen("/tmp/lap_status.txt", "w");

    LapTimer lt;
    if (haveLine) lt.setStartLine(l1, o1, l2, o2);

    if (sim) { simulate(lt, st, logf); fclose(st); if (logf) fclose(logf); return 0; }

    int fd = openSerial(port.c_str(), baud);
    if (fd < 0) {
        fprintf(stderr, "[LT] 无法打开 %s — 请检查 SIM7600 是否开机/接线 (ttyUSB1) 或改 --port\n", port.c_str());
        return 1;
    }
    printf("[LT] GPS 记圈器运行中: %s @%d baud\n", port.c_str(), baud);
    printf("[LT] 起点线: %s\n", lt.start.set ? "已由命令行指定" : "未设 — 跑动中按 S/E 设定");
    printf("[LT] 交互: S/E=设起点线两点  R=重置  Q=退出\n");

    // 终端输入也转 raw, 免回车
    struct termios oldt, newt;
    tcgetattr(0, &oldt);
    newt = oldt;
    newt.c_lflag &= ~(ICANON | ECHO);
    newt.c_cc[VMIN] = 0; newt.c_cc[VTIME] = 0;
    tcsetattr(0, TCSANOW, &newt);

    std::string buf;
    struct pollfd pfd[2];
    pfd[0].fd = fd; pfd[0].events = POLLIN;
    pfd[1].fd = 0;  pfd[1].events = POLLIN;
    double mono = 0;
    int lastSec = -1;
    int lastLogged = 0;
    int pending_pts[2] = {0, 0};   // 交互记录的起点线端点 (0/1)
    Fix lastFix;                   // 最近一次有效 fix (供 S/E 设线用)

    bool running = true;
    while (running) {
        int pr = poll(pfd, 2, 200);
        if (pr < 0) break;
        if (pfd[0].revents & POLLIN) {
            char c;
            while (read(fd, &c, 1) == 1) {
                if (c == '\n' || c == '\r') {
                    if (!buf.empty()) {
                        Fix f;
                        if (parseRMC(buf.c_str(), f) || parseGGA(buf.c_str(), f)) {
                            if (f.valid) {
                                lastFix = f;
                                mono += 0.2;
                                lt.onFix(f, mono);
                                lt.tick(mono);
                            }
                        }
                        buf.clear();
                    }
                } else if (buf.size() < 200) buf += c;
            }
        }
        if (pfd[1].revents & POLLIN) {
            char c;
            while (read(0, &c, 1) == 1) {
                if (c == 's' || c == 'S') {
                    // 记录当前最近 fix 为起点线端点 —— 用上一次解析的位置
                    if (!lt.start.set) {
                        pending_pts[0] = 1;
                        printf("[LT] S: 起点线 1 号点待捕获 (需一个有效 GPS fix)...\n");
                    }
                } else if (c == 'e' || c == 'E') {
                    if (lt.start.set || pending_pts[0]) pending_pts[1] = 1;
                    else printf("[LT] 请先按 S 设起点线 1 号点\n");
                } else if (c == 'r' || c == 'R') {
                    lt.reset(); printf("[LT] 已重置圈数\n");
                } else if (c == 'q' || c == 'Q') { running = false; }
            }
        }
        // 每秒刷新状态文件与终端
        int sec = (int)mono;
        if (sec != lastSec) {
            lastSec = sec;
            writeStatus(st, lt);
            if (lt.lap_count > lastLogged) {   // 有新圈 → 写 CSV
                logLap(logf, lt);
                lastLogged = lt.lap_count;
            }
            if (lt.start.set) {
                printf("\r[LAP %d] run %.1fs  last %.2fs  best %.2fs   ",
                       lt.lap_count, lt.current_lap_s, lt.last_lap_s, lt.best_lap_s);
                fflush(stdout);
            } else {
                printf("\r[LT] 等待起点线... (S/E 设定)  lat=%.6f lon=%.6f   ",
                       lastFix.lat, lastFix.lon);
                fflush(stdout);
            }
        }
        // 处理 S/E 端点捕获: 记录最近 fix
        if ((pending_pts[0] || pending_pts[1]) && lastFix.valid) {
            if (pending_pts[0]) {
                lt.start.lat1 = lastFix.lat; lt.start.lon1 = lastFix.lon;
                pending_pts[0] = 0;
                printf("\n[LT] 起点线 1 号点: %.6f, %.6f (再按 E 设 2 号点)\n",
                       lastFix.lat, lastFix.lon);
            } else if (pending_pts[1]) {
                lt.start.lat2 = lastFix.lat; lt.start.lon2 = lastFix.lon;
                lt.start.set = true;
                pending_pts[1] = 0;
                printf("\n[LT] 起点线已设定: (%.6f,%.6f)-(%.6f,%.6f), 自动记圈开始!\n",
                       lt.start.lat1, lt.start.lon1, lt.start.lat2, lt.start.lon2);
                lt.reset();
            }
        }
    }

    tcsetattr(0, TCSANOW, &oldt);
    close(fd);
    if (logf) fclose(logf);
    if (st) fclose(st);
    printf("\n[LT] 结束。共 %d 圈, 最快 %.2fs\n", lt.lap_count, lt.best_lap_s);
    return 0;
}
