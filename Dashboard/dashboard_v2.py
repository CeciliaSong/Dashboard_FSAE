#!/usr/bin/env python3
"""
FS Dashboard v2 — 示意图版
白色背景 + 青色(teal)面板
顶部全宽「Power条」横幅 + 三列布局:
  左列: BAT Temp / SOC / Indicator
  中列: 保持现状 (白色速度框: RPM + 计时 + 赛段 + 速度 + 功率条 + G力球)
  右列: INV Temp / TC State / Indicator
"""

import pygame, sys, math, os

pygame.init()
W, H = 1920, 1080
FPS = 60
clock = pygame.time.Clock()

# ─── Palette ─────────────────────────────────────────────────
WHITE   = (0xFF, 0xFF, 0xFF)
TEAL    = (0x00, 0xA8, 0xA8)
TEAL_D  = (0x00, 0x78, 0x78)
INK     = (0x10, 0x28, 0x28)      # 面板上深色文字
BLACK   = (0x10, 0x10, 0x10)
DARK    = (0x2A, 0x2A, 0x2A)
GRAY    = (0x90, 0x90, 0x90)
ORANGE  = (0xFF, 0x8C, 0x00)
GREEN   = (0x00, 0xE0, 0x50)
RED     = (0xFF, 0x00, 0x00)
YELLOW  = (0xFF, 0xD7, 0x00)
CYAN    = (0x4D, 0xA3, 0xFF)
LIME    = (0xB5, 0xE6, 0x1D)
SECT_P  = (0xA0, 0x20, 0xF0)
SECT_Y  = (0xFF, 0xD7, 0x00)
TEAL_C  = (0x00, 0xE0, 0xE0)      # 亮青 (横幅内)

# ─── Fonts ───────────────────────────────────────────────────
DIR  = "/usr/share/fonts/truetype"
MONO = os.path.join(DIR, "dejavu/DejaVuSansMono-Bold.ttf")
SANS = os.path.join(DIR, "dejavu/DejaVuSans-Bold.ttf")
_fc = {}
def F(sz, p=SANS):
    k = (sz, p)
    if k not in _fc: _fc[k] = pygame.font.Font(p, sz)
    return _fc[k]

def txt(surf, text, sz, color, cx, cy, f=SANS, align='c'):
    img = F(sz, f).render(str(text), True, color)
    r = img.get_rect()
    if   align == 'c': r.center = (cx, cy)
    elif align == 'l': r.midleft = (cx, cy)
    elif align == 'r': r.midright = (cx, cy)
    surf.blit(img, r)

# ─── Data ────────────────────────────────────────────────────
class DashData:
    def __init__(self, kmh_per_rpm=0.012):
        self.speed_rpm = 0; self.speed_kmh = 0; self.torq = 0
        self.mtr_temp = 35; self.mcu_temp = 50
        self.vdc = 355.0; self.idc = 0.0; self.soc = 85
        self.lap = 0.0; self.gx = 0.0; self.gy = -1.0
        self.hv_ready = True; self.mcu_rdy = True; self.prchg = True
        self.kmh_per_rpm = kmh_per_rpm
        self.foc = False; self.fov = False; self.fuv = False
        self.fop = False; self.fmt = False; self.fit = False
        self.frs = False; self.fbspd = False
        self.sector1 = 0; self.sector2 = 0; self.sector3 = 0
        self.s1_ok = True; self.s2_ok = False; self.s3_ok = False
        self.brake_pressure = 0.0
        # v2 新增
        self.tc_on = True          # 牵引力控制开关
        self.tc_int = 0.0          # 当前 TC 介入量 0-100
        self.power_kw = 0.0        # 当前功率 (kW, 正=驱动 负=回充)
        self.regen_kw = 0.0        # 回充功率上限
        self.drive_kw = 0.0        # 驱动功率上限

    def update(self):
        self.speed_kmh = max(0, self.speed_rpm * self.kmh_per_rpm)
        self.soc = int(max(0, min(100, self.soc)))
        self.power_kw = self.vdc * self.idc / 1000.0

# ══════════════════════════════════════════════════════════════
class Dashboard:
    def __init__(self, screen, d):
        self.screen = screen; self.d = d
        self.running = True; self.sim_t = 0.0; self.demo = True

    def handle(self):
        for e in pygame.event.get():
            if e.type == pygame.QUIT: self.running = False
            elif e.type == pygame.KEYDOWN:
                if e.key == pygame.K_ESCAPE: self.running = False
                elif e.key == pygame.K_SPACE: self.demo = not self.demo

    def update(self):
        self.sim_t += 1.0 / FPS; t = self.sim_t; d = self.d
        if self.demo:
            sp = min(130, max(0, 130 * (1 - math.exp(-t * 0.10)) + 20 * math.sin(t * 0.22)))
            d.speed_rpm = sp / d.kmh_per_rpm
            d.torq = max(200, 700 - 400 * math.exp(-t * 0.20) + 100 * math.sin(t * 0.10))
            d.mtr_temp = min(95, 35 + t * 0.35 + 10 * math.sin(t * 0.04))
            d.mcu_temp = min(90, 50 + t * 0.30 + 8 * math.sin(t * 0.05))
            d.vdc = 355 + 15 * math.cos(t * 0.07) - (d.torq / 1000) * 25
            d.idc = d.torq * 0.10 + 15 * math.sin(t * 0.30)
            d.soc = max(8, 90 - t * 0.10)
            d.lap = t; d.gx = 0.30 * math.sin(t * 0.30); d.gy = -0.08 * math.sin(t * 0.22)
            d.hv_ready = True; d.mcu_rdy = t > 0.3; d.prchg = t > 0.6
            d.foc = abs(math.sin(t * 0.7)) < 0.008
            d.fbspd = abs(math.sin(t * 0.13)) < 0.012
            d.sector1 = t * 0.3; d.sector2 = t * 0.35; d.sector3 = t * 0.25
            d.s1_ok = (int(t) % 7 < 3); d.s2_ok = (int(t) % 5 < 2); d.s3_ok = (int(t) % 6 < 2)
            d.brake_pressure = 20 + 15 * abs(math.sin(t * 0.45))
            # v2: TC 状态 (每 5s 切换 ON/OFF, ON 时介入量随打滑变化)
            d.tc_on = (int(t / 5) % 2 == 0)
            d.tc_int = (35 + 55 * abs(math.sin(t * 0.30))) if d.tc_on else 0.0
            d.drive_kw = 90.0; d.regen_kw = 60.0
        d.update()

    # ── 顶部 Power 横幅 ────────────────────────────────────
    def drawPowerBanner(self, y, h):
        surf = self.screen; d = self.d
        pygame.draw.rect(surf, TEAL, (0, y, W, h))
        # 左侧标签
        txt(surf, "POWER", 30, WHITE, 60, y + h // 2, align='l')
        txt(surf, "kW", 26, TEAL_C, 120, y + h // 2 + 30, align='l')
        # 中央大数字
        txt(surf, f"{d.power_kw:+.1f}", 84, WHITE, W // 2, y + h // 2 - 6, MONO)
        # 底部双向条: 中心 0, 左=回充(红) 右=驱动(绿)
        bw, bh, bx = 900, 22, (W - 900) // 2
        by = y + h - bh - 18
        pygame.draw.rect(surf, DARK, (bx, by, bw, bh))
        half = bw // 2
        # 驱动 (右半)
        dr_pct = min(1.0, max(0.0, d.power_kw / max(d.drive_kw, 1)))
        if dr_pct > 0:
            pygame.draw.rect(surf, LIME, (bx + half, by, int(half * dr_pct), bh))
        # 回充 (左半)
        rg_pct = min(1.0, max(0.0, -d.power_kw / max(d.regen_kw, 1)))
        if rg_pct > 0:
            pygame.draw.rect(surf, RED, (bx + half - int(half * rg_pct), by, int(half * rg_pct), bh))
        pygame.draw.line(surf, WHITE, (bx + half, by), (bx + half, by + bh), 2)
        txt(surf, "REC", 18, WHITE, bx + half - 30, by + bh + 14, align='r')
        txt(surf, "DRV", 18, WHITE, bx + half + 30, by + bh + 14, align='l')

    # ── 温度卡片 ───────────────────────────────────────────
    def drawTempCard(self, x, y, w, h, title, temp):
        surf = self.screen
        pygame.draw.rect(surf, TEAL, (x, y, w, h))
        pygame.draw.rect(surf, WHITE, (x, y, w, 4))
        txt(surf, title, 30, WHITE, x + w // 2, y + 34)
        tc = GREEN if temp < 60 else (YELLOW if temp < 80 else RED)
        txt(surf, f"{int(temp)}°C", 72, WHITE, x + w // 2, y + h // 2 + 10, MONO)
        # 温度横条
        bar_w = w - 48; bar_h = 22; bx = x + 24; by = y + h - 70
        pygame.draw.rect(surf, DARK, (bx, by, bar_w, bar_h))
        fw = int(bar_w * min(1.0, temp / 120))
        if fw > 0: pygame.draw.rect(surf, tc, (bx, by, fw, bar_h))
        # 刻度 60/80
        for mk, mc in ((60, GREEN), (80, YELLOW)):
            mx = bx + int(bar_w * mk / 120)
            pygame.draw.line(surf, mc, (mx, by - 3), (mx, by + bar_h + 3), 2)

    # ── SOC 卡片 ───────────────────────────────────────────
    def drawSOC(self, x, y, w, h):
        surf = self.screen; d = self.d
        pygame.draw.rect(surf, TEAL, (x, y, w, h))
        pygame.draw.rect(surf, WHITE, (x, y, w, 4))
        txt(surf, "SOC", 30, WHITE, x + w // 2, y + 34)
        sc = GREEN if d.soc > 50 else (YELLOW if d.soc > 20 else RED)
        txt(surf, f"{d.soc}%", 76, WHITE, x + w // 2, y + h // 2 + 10, MONO)
        bar_w = w - 48; bar_h = 22; bx = x + 24; by = y + h - 70
        pygame.draw.rect(surf, DARK, (bx, by, bar_w, bar_h))
        fw = int(bar_w * d.soc / 100)
        if fw > 0: pygame.draw.rect(surf, sc, (bx, by, fw, bar_h))

    # ── TC State 卡片 ──────────────────────────────────────
    def drawTC(self, x, y, w, h):
        surf = self.screen; d = self.d
        pygame.draw.rect(surf, TEAL, (x, y, w, h))
        pygame.draw.rect(surf, WHITE, (x, y, w, 4))
        txt(surf, "TC STATE", 30, WHITE, x + w // 2, y + 34)
        if d.tc_on:
            state, col = ("TC ON", GREEN) if d.tc_int < 5 else ("TC INT", ORANGE)
        else:
            state, col = ("TC OFF", GRAY)
        txt(surf, state, 56, col, x + w // 2, y + h // 2 - 8, MONO)
        # 介入条
        bar_w = w - 48; bar_h = 22; bx = x + 24; by = y + h - 70
        pygame.draw.rect(surf, DARK, (bx, by, bar_w, bar_h))
        fw = int(bar_w * min(1.0, d.tc_int / 100))
        if fw > 0: pygame.draw.rect(surf, ORANGE if d.tc_int > 0 else GREEN, (bx, by, fw, bar_h))
        txt(surf, "INT", 18, WHITE, x + w // 2, by + bar_h + 16)

    # ── Indicator 卡片 ─────────────────────────────────────
    def drawIndicator(self, x, y, w, h, lights):
        surf = self.screen
        pygame.draw.rect(surf, TEAL, (x, y, w, h))
        pygame.draw.rect(surf, WHITE, (x, y, w, 4))
        txt(surf, "INDICATOR", 30, WHITE, x + w // 2, y + 34)
        n = len(lights); iw = w // n
        for i, (lbl, on, col) in enumerate(lights):
            lcx = x + i * iw + iw // 2; ly = y + h // 2 + 10
            pygame.draw.circle(surf, col if on else DARK, (lcx, ly), 16)
            if on:
                for gr in range(30, 6, -5):
                    g = pygame.Surface((gr * 2, gr * 2), pygame.SRCALPHA)
                    pygame.draw.circle(g, (*col, max(12, 90 - gr * 4)), (gr, gr), gr)
                    surf.blit(g, (lcx - gr, ly - gr))
            txt(surf, lbl, 22, WHITE if on else GRAY, lcx, ly + 36)

    # ── 中央白色框 (保持现状) ─────────────────────────────
    def drawCenter(self, x, y, w, h):
        surf = self.screen; d = self.d
        pygame.draw.rect(surf, WHITE, (x, y, w, h))
        pygame.draw.rect(surf, ORANGE, (x, y, w, 5))
        pygame.draw.rect(surf, BLACK, (x, y, 5, h))
        pygame.draw.rect(surf, BLACK, (x + w - 5, y, 5, h))

        pad = 16
        # 左/右功率条 (白色框内 75/25)
        pbw = 34; pbh = h - pad * 2; pby = y + pad
        split_y = pby + int(pbh * 0.75)
        out_pct = min(1.0, max(0.0, d.power_kw / max(d.drive_kw, 1)))
        brk_pct = min(1.0, max(0.0, d.brake_pressure / 60.0))
        for pdx in (x + pad, x + w - pbw - pad):
            pygame.draw.rect(surf, DARK, (pdx, pby, pbw, pbh))
            out_h = int(pbh * 0.75)
            fh_out = int(out_h * out_pct / 0.75)
            if fh_out > 0: pygame.draw.rect(surf, LIME, (pdx, pby + out_h - fh_out, pbw, fh_out))
            brk_h = int(pbh * 0.25)
            fh_brk = int(brk_h * brk_pct / 0.25)
            if fh_brk > 0: pygame.draw.rect(surf, RED, (pdx, pby, pbw, fh_brk))
            pygame.draw.line(surf, GRAY, (pdx, split_y), (pdx + pbw, split_y), 2)

        # 内容区 (功率条之间)
        cx0 = x + pad + pbw + 10
        cw0 = w - (pad + pbw + 10) * 2

        # RPM 竖条 (左, 0-4k 红区)
        rpm_w = 150
        rx = cx0; ry = y + 14; rh = h - 28
        pygame.draw.rect(surf, (0xE8, 0xE8, 0xE8), (rx, ry, rpm_w, rh))
        MAX_RPM = 4000.0
        ratio = min(1.0, abs(d.speed_rpm) / MAX_RPM)
        red_y = ry + int(rh * 0.90)
        pygame.draw.rect(surf, (0xF8, 0xD0, 0xD0), (rx, red_y, rpm_w, ry + rh - red_y))
        ac = (0x00, 0x88, 0x00) if ratio < 0.9 else RED
        fh_ = int(rh * ratio)
        if fh_ > 0: pygame.draw.rect(surf, ac, (rx, ry + rh - fh_, rpm_w, fh_))
        txt(surf, f"{int(abs(d.speed_rpm))}", 30, BLACK, rx + rpm_w // 2, ry + 24, MONO)
        txt(surf, "RPM", 18, GRAY, rx + rpm_w // 2, ry + 52)
        txt(surf, "4k", 16, GRAY, rx + rpm_w // 2, red_y - 2, MONO)
        txt(surf, "0", 16, GRAY, rx + rpm_w // 2, ry + rh + 2, MONO)

        # 主区
        mx0 = rx + rpm_w + 12; mw = cw0 - rpm_w - 12
        mc = mx0 + mw // 2

        # 计时器
        mm = int(d.lap // 60); ss = int(d.lap % 60); ms = int((d.lap - int(d.lap)) * 1000)
        txt(surf, f"{mm:02d}:{ss:02d}.{ms:03d}", 56, BLACK, mc, y + 30, MONO)

        # 赛段
        sh = 26; sw_ = 120; sg = 6
        st = sw_ * 3 + sg * 2; sx_ = mc - st // 2; sy_ = y + 62
        for i, (val, best) in enumerate([
                (d.sector1, d.s1_ok), (d.sector2, d.s2_ok), (d.sector3, d.s3_ok)]):
            sxx = sx_ + i * (sw_ + sg)
            col = SECT_P if best else SECT_Y
            pygame.draw.rect(surf, col, (sxx, sy_, sw_, sh))
            txt(surf, f"S{i + 1}  {val:.2f}", 18, BLACK, sxx + sw_ // 2, sy_ + sh // 2, MONO)

        # 速度
        spd_cy = y + h // 2 + 28
        txt(surf, f"{int(d.speed_kmh)}", 160, BLACK, mc, spd_cy - 20, MONO)
        txt(surf, "km/h", 28, GRAY, mc, spd_cy + 62)

        # G 力球
        gs = 110; gcx = mc; gcy = y + h - gs // 2 - 26
        pygame.draw.circle(surf, (0xD0, 0xD0, 0xD0), (gcx, gcy), gs // 2)
        pygame.draw.circle(surf, GRAY, (gcx, gcy), gs // 2, 2)
        pygame.draw.line(surf, GRAY, (gcx - gs // 2, gcy), (gcx + gs // 2, gcy), 1)
        pygame.draw.line(surf, GRAY, (gcx, gcy - gs // 2), (gcx, gcy + gs // 2), 1)
        pygame.draw.circle(surf, GRAY, (gcx, gcy), gs // 4, 1)
        mo = gs // 2 - 14
        bx2 = max(gcx - mo, min(gcx + mo, gcx + int(d.gx * mo)))
        by2 = max(gcy - mo, min(gcy + mo, gcy + int(d.gy * mo)))
        pygame.draw.circle(surf, RED, (bx2, by2), 10)
        pygame.draw.circle(surf, WHITE, (bx2, by2), 10, 2)
        txt(surf, f"{math.sqrt(d.gx ** 2 + d.gy ** 2):.1f}g", 18, GRAY, gcx, gcy + gs // 2 + 14, MONO)

    def draw(self):
        surf = self.screen; d = self.d
        surf.fill(WHITE)

        GAP = 14
        BANNER_H = 130
        SIDE_W = 420
        top = BANNER_H + GAP
        ch = H - top - GAP
        cx = SIDE_W + GAP
        cw = W - 2 * SIDE_W - 2 * GAP

        # 顶部 Power 横幅
        self.drawPowerBanner(0, BANNER_H)

        # 左列 (3 卡片)
        lx, lw = 0, SIDE_W
        card_h = (ch - GAP * 2) // 3
        self.drawTempCard(lx, top, lw, card_h, "BAT TEMP", d.mtr_temp)
        self.drawSOC(lx, top + card_h + GAP, lw, card_h)
        self.drawIndicator(lx, top + (card_h + GAP) * 2, lw, ch - (card_h + GAP) * 2,
                           [("HV", d.hv_ready, GREEN), ("MCU", d.mcu_rdy, GREEN), ("PRC", d.prchg, CYAN)])

        # 中列 (保持现状)
        self.drawCenter(cx, top, cw, ch)

        # 右列 (3 卡片)
        rx = cx + cw + GAP
        self.drawTempCard(rx, top, SIDE_W, card_h, "INV TEMP", d.mcu_temp)
        self.drawTC(rx, top + card_h + GAP, SIDE_W, card_h)
        self.drawIndicator(rx, top + (card_h + GAP) * 2, SIDE_W, ch - (card_h + GAP) * 2,
                           [("BSPD", d.fbspd, RED), ("TC", d.tc_on, CYAN), ("FLT", d.foc, RED)])

        txt(surf, "DEMO" if self.demo else "LIVE", 14, GRAY, W // 2, H - 4)
        pygame.display.flip()

    def run(self):
        frame = 0
        while self.running:
            self.handle(); self.update(); self.draw()
            if frame == 3:
                p = os.path.join(os.path.dirname(__file__) or ".", "dashboard_v2_snapshot.png")
                pygame.image.save(self.screen, p); print(f"[SNAPSHOT] {p}")
            frame += 1; clock.tick(FPS)
        pygame.quit(); sys.exit()

if __name__ == "__main__":
    screen = pygame.display.set_mode((W, H))
    pygame.display.set_caption("FS Dashboard v2")
    Dashboard(screen, DashData()).run()
