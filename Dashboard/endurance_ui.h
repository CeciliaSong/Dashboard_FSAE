// Included after the SDL drawing helpers in dashboard.cpp.
static const char *enduranceFont() {
    static const char *path = [] {
        const char *candidates[] = {
            "./msyh.ttc",
            "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
            "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
            "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc"
        };
        for (const char *candidate : candidates)
            if (::access(candidate, R_OK) == 0) return candidate;
        return FONT_SANS;
    }();
    return path;
}

static const Col END_GREEN{53, 212, 119}, END_YELLOW{255, 197, 71};
static const Col END_RED{215, 25, 32}, END_BLUE{66, 200, 245};
static const Col END_WHITE{242, 245, 247}, END_GRAY{166, 176, 188};
static const Col END_CARD{21, 29, 38}, END_TRACK{32, 43, 53};

static Col enduranceTemperatureColor(double temperature, bool battery) {
    if (temperature > (battery ? 60 : 100)) return END_RED;
    if (temperature > (battery ? 45 : 70)) return END_YELLOW;
    return END_GREEN;
}

static void enduranceCard(const SDL_Rect &r, const char *label, const char *unit,
                          double value, bool valid, int decimals, int size,
                          Col value_color, Col label_color = END_GRAY) {
    fillRect(r.x, r.y, r.w, r.h, END_CARD);
    drawText(label, 36, label_color, r.x + 30, r.y + 40, enduranceFont(), A_L);
    char text[48];
    if (valid) std::snprintf(text, sizeof(text), "%.*f", decimals, value);
    else std::snprintf(text, sizeof(text), "--");
    drawText(text, size, valid ? value_color : END_GRAY,
             r.x + r.w / 2, r.y + r.h / 2 + 12, FONT_MONO);
    drawText(unit, 28, END_GRAY, r.x + r.w / 2, r.y + r.h - 34, enduranceFont());
}

static void drawMayaDashboard(const fsc::CarSnapshot &d, bool demo, double) {
    const bool m = demo || d.maya.feedback_live;
    const bool b = demo || d.bms_alive;
    const bool mt = demo || d.maya.temperature_live;
    const bool bt = demo || (b && d.bms_temperature_live);
    const double rpm = demo ? d.speed_rpm : d.maya.rpm;
    const double motor_temp = demo ? d.mtr_temp : d.maya.motor_temp;
    const double controller_temp = demo ? d.mcu_temp : d.maya.inverter_temp;
    const double battery_temp = demo ? 38.0 : d.bms_max_temp;
    const double voltage = demo ? d.vdc : d.pack_voltage;
    const double current = demo ? d.idc : d.pack_current;
    fillRect(0, 0, W, H, Col{8, 12, 16});

    // The gradient is anchored to the complete 0–4700 RPM scale.
    fillRect(60, 48, 1800, 62, END_TRACK);
    const int filled = m ? static_cast<int>(1800 * std::clamp(rpm / 4700.0, 0.0, 1.0)) : 0;
    for (int x = 0; x < filled; ++x) {
        const double ratio = x / 1799.0;
        const bool upper = ratio > 0.72;
        const Col from = upper ? END_YELLOW : END_GREEN;
        const Col to = upper ? END_RED : END_YELLOW;
        const double blend = upper ? (ratio - 0.72) / 0.28
                                   : std::clamp((ratio - 0.45) / 0.27, 0.0, 1.0);
        const Col color{
            static_cast<Uint8>(from.r + (to.r - from.r) * blend),
            static_cast<Uint8>(from.g + (to.g - from.g) * blend),
            static_cast<Uint8>(from.b + (to.b - from.b) * blend)};
        fillRect(60 + x, 48, 1, 62, color);
    }

    const Col soc_color = d.soc < 10 ? END_RED : d.soc < 30 ? END_YELLOW : END_GREEN;
    enduranceCard({60, 146, 460, 322}, "SOC", "%", d.soc, b, 0, 140, soc_color);
    fillRect(90, 447, 400, 8, END_TRACK);
    if (b) fillRect(90, 447, static_cast<int>(400 * std::clamp(d.soc / 100.0, 0.0, 1.0)),
                    8, soc_color);
    enduranceCard({60, 492, 460, 322}, "电压", "V", voltage, b, 1, 112, END_WHITE);
    enduranceCard({544, 146, 832, 668}, "", "km/h", d.speed_kmh, m, 0, 300, END_WHITE);
    enduranceCard({1400, 146, 460, 322}, "当前功率", "kW",
                  voltage * current / 1000.0, b, 1, 112, END_WHITE, END_BLUE);
    enduranceCard({1400, 492, 460, 322}, "平均功率", "kW",
                  demo ? voltage * current / 1000.0 : d.average_battery_kw,
                  demo || d.power_sample_seconds > 0, 1, 112, END_WHITE, END_BLUE);
    char elapsed[64];
    const int seconds = static_cast<int>(d.power_sample_seconds);
    std::snprintf(elapsed, sizeof(elapsed), "统计时长 %02d:%02d:%02d",
                  seconds / 3600, seconds / 60 % 60, seconds % 60);
    drawText(elapsed, 23, END_GRAY, 1630, 740, enduranceFont());

    enduranceCard({60, 846, 584, 190}, "电池", "℃", battery_temp, bt, 0, 80,
                  enduranceTemperatureColor(battery_temp, true));
    enduranceCard({668, 846, 584, 190}, "电机", "℃", motor_temp, mt, 0, 80,
                  enduranceTemperatureColor(motor_temp, false));
    enduranceCard({1276, 846, 584, 190}, "MCU", "℃", controller_temp, m, 0, 80,
                  enduranceTemperatureColor(controller_temp, false));
    if (demo) drawText("DEMO", 24, END_YELLOW, W / 2, 125, FONT_MONO);

    // Flash the background at 1 Hz; keep the message continuously visible.
    const char *alarm = nullptr;
    if (!demo) {
        if (!m && !b) alarm = "MCU / BMS 数据中断";
        else if (!m) alarm = "MCU 数据中断";
        else if (!b) alarm = "BMS 数据中断";
        else if (!mt || !bt || !d.bms_alarm_live) alarm = "温度或报警数据中断";
        else if (d.maya.dtc1 || d.maya.dtc2) alarm = "电机控制器故障";
        else if (d.bms_alarm_level || d.bms_alarm.max_level || d.bms_state == 7)
            alarm = "BMS 故障";
    }
    if (alarm) {
        fillRect(0, 0, W, H, (SDL_GetTicks64() / 500) % 2 ? Col{80, 8, 12} : END_RED);
        drawText(alarm, 100, WHITE, W / 2, H / 2 - 50, enduranceFont());
        char detail[100];
        if (m && b && d.bms_alarm_live) {
            std::snprintf(detail, sizeof(detail), "MCU DTC %02X / %02X    BMS ALARM %d",
                          d.maya.dtc1, d.maya.dtc2, d.bms_alarm_level);
        } else {
            std::snprintf(detail, sizeof(detail), "CAN0 DATA UNAVAILABLE");
        }
        drawText(detail, 36, WHITE, W / 2, H / 2 + 90, FONT_MONO);
    }
}
