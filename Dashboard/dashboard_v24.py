#!/usr/bin/env python3
"""
FS Dashboard — Formula Student EV — v24 (new layout, keep v23 colors)
参考示意图布局 (配色完全沿用 v23), 按用户反馈精简:
  顶部: POWER (LVGL 能量条形式: 暗底 + 青填充 + 黄标记线)
  左列(绿面板): BAT Temp / SOC / STATUS(HV/MCU/PRCHG)
  中列: 白色框 (计时/赛段/速度/G力球) — 无 RPM/能量条/功率条/信息面板
  右列(绿面板): INV Temp / TC State / FAULTS(底部 8 故障灯移上来)
  无底部故障条, 无斜纹装饰
"""

import pygame, sys, math, os

pygame.init()
W, H = 1920, 1080
FPS = 60
clock = pygame.time.Clock()

# ─── Palette (与 v23 完全一致) ─────────────────────────────────
BLACK   = (0x00, 0x00, 0x00)
WHITE   = (0xFF, 0xFF, 0xFF)
ORANGE  = (0xFF, 0x8C, 0x00)
GREEN   = (0x00, 0xE0, 0x50)
RED     = (0xFF, 0x00, 0x00)
YELLOW  = (0xFF, 0xD7, 0x00)
CYAN    = (0x4D, 0xA3, 0xFF)
GRAY    = (0x80, 0x80, 0x80)
DARK    = (0x1A, 0x1A, 0x1A)
LIME    = (0xB5, 0xE6, 0x1D)
BAT_CLR = (0xAD, 0xD8, 0xE6)
SECT_P  = (0xA0, 0x20, 0xF0)
SECT_Y  = (0xFF, 0xD7, 0x00)
PANEL   = (0x00, 0x00, 0x00)   # 左右列面板: 黑色
PANEL_D = (0x40, 0x40, 0x40)   # 面板分隔线: 深灰

# ─── Fonts ───────────────────────────────────────────────────
DIR  = "/usr/share/fonts/truetype"
MONO = os.path.join(DIR, "dejavu/DejaVuSansMono-Bold.ttf")
SANS = os.path.join(DIR, "dejavu/DejaVuSans-Bold.ttf")
_fc = {}
def F(sz,p=SANS):
    k=(sz,p)
    if k not in _fc: _fc[k]=pygame.font.Font(p,sz)
    return _fc[k]

def txt(surf,text,sz,color,cx,cy,f=SANS,align='c'):
    img=F(sz,f).render(str(text),True,color)
    r=img.get_rect()
    if   align=='c': r.center=(cx,cy)
    elif align=='l': r.midleft=(cx,cy)
    elif align=='r': r.midright=(cx,cy)
    surf.blit(img,r)

# ─── Data ────────────────────────────────────────────────────
class DashData:
    def __init__(self,kmh_per_rpm=0.012):
        self.speed_rpm=0; self.speed_kmh=0; self.torq=0
        self.mtr_temp=35; self.mcu_temp=85
        self.vdc=355.0; self.idc=0.0; self.soc=15
        self.lap=0.0; self.gx=0.0; self.gy=0.0
        self.hv_ready=True; self.mcu_rdy=True; self.prchg=True
        self.kmh_per_rpm=kmh_per_rpm
        self.foc=False;self.fov=False;self.fuv=False
        self.fop=False;self.fmt=False;self.fit=False
        self.frs=False;self.fbspd=False
        self.sector1=0;self.sector2=0;self.sector3=0
        self.s1_ok=True;self.s2_ok=False;self.s3_ok=False
        self.brake_pressure=0.0  # bar
        self.tc_on=True          # 牵引力控制状态

    def update(self):
        self.speed_kmh=max(0,self.speed_rpm*self.kmh_per_rpm)
        self.soc=int(max(0,min(100,self.soc)))

    @property
    def kw(self): return abs(self.vdc*self.idc/1000.0)

FLTS=[("OC","foc"),("OV","fov"),("UV","fuv"),("OP","fop"),
      ("MT","fmt"),("IT","fit"),("RS","frs"),("BSPD","fbspd")]

# ══════════════════════════════════════════════════════════════
class Dashboard:
    def __init__(self,screen,d):
        self.screen=screen; self.d=d
        self.running=True; self.sim_t=0.0; self.demo=True

    def handle(self):
        for e in pygame.event.get():
            if e.type==pygame.QUIT: self.running=False
            elif e.type==pygame.KEYDOWN:
                if e.key==pygame.K_ESCAPE: self.running=False
                elif e.key==pygame.K_SPACE: self.demo=not self.demo

    def update(self):
        self.sim_t+=1.0/FPS; t=self.sim_t; d=self.d
        if self.demo:
            sp=min(130,max(0,130*(1-math.exp(-t*0.10))+20*math.sin(t*0.22)))
            d.speed_rpm=sp/d.kmh_per_rpm
            d.torq=max(200,700-400*math.exp(-t*0.20)+100*math.sin(t*0.10))
            d.mtr_temp=min(95,35+t*0.35+10*math.sin(t*0.04))
            d.mcu_temp=min(90,50+t*0.30+8*math.sin(t*0.05))
            d.vdc=355+15*math.cos(t*0.07)-(d.torq/1000)*25
            d.idc=d.torq*0.10+15*math.sin(t*0.30)
            d.soc=max(8,90-t*0.10)
            d.lap=t; d.gx=0.30*math.sin(t*0.30); d.gy=-0.08*math.sin(t*0.22)
            d.hv_ready=True; d.mcu_rdy=t>0.3; d.prchg=t>0.6
            d.foc=abs(math.sin(t*0.7))<0.008
            d.sector1=t*0.3; d.sector2=t*0.35; d.sector3=t*0.25
            d.s1_ok=(int(t)%7<3); d.s2_ok=(int(t)%5<2); d.s3_ok=(int(t)%6<2)
            d.brake_pressure=20+15*abs(math.sin(t*0.45))
            d.tc_on=(int(t*0.6)%2==0)   # TC 状态模拟
        d.update()

    # ── 指示灯 ──
    def light(self,surf,cx,cy,on,col,r=10):
        if on:
            for rr in range(r+4,2,-4):
                g=pygame.Surface((rr*2,rr*2),pygame.SRCALPHA)
                pygame.draw.circle(g,(*col,max(10,80-rr*5)),(rr,rr),rr)
                surf.blit(g,(cx-rr,cy-rr))
        pygame.draw.circle(surf,col if on else DARK,(cx,cy),r)
        if on: pygame.draw.circle(surf,WHITE,(cx,cy),r,2)

    def draw(self):
        surf=self.screen; d=self.d
        surf.fill(BLACK)

        # ── LAYOUT ──
        G = 14
        PB_H = 110        # POWER 横幅高
        TOP  = PB_H + G   # 主区顶部
        BOT  = 24         # 底部仅留 DEMO 标签
        panel_w = 420     # 左右列宽度
        cy = TOP + G
        ch = H - TOP - BOT - G*2
        cx = panel_w + G
        cw = W - panel_w*2 - G*2
        box_x = cx; box_w = cw   # 中列 = 白色框占满

        # ════════════════════════════════════════════
        # 顶部 POWER (制动/输出指示条: 无具体数值)
        #   输出区(左75%): LIME 从左侧填充
        #   制动区(右25%): RED 从右侧填充
        # ════════════════════════════════════════════
        pygame.draw.rect(surf,DARK,(0,0,W,PB_H))
        pygame.draw.rect(surf,CYAN,(0,0,W,3))
        txt(surf,"POWER",26,GRAY,26,38,align='l')
        pbx,pby,pbw,pbh=240,PB_H-52,W-480,36
        pygame.draw.rect(surf,DARK,(pbx,pby,pbw,pbh))
        out_w = int(pbw*0.75)     # 输出区宽 (左 75%)
        brk_w = pbw-out_w         # 制动区宽 (右 25%)
        out_ratio=min(1.0,d.kw/150.0)          # 瞬时输出功率
        if out_ratio>0: pygame.draw.rect(surf,LIME,(pbx,pby,int(out_w*out_ratio),pbh))
        brk_ratio=min(1.0,d.brake_pressure/100.0)  # 瞬时制动
        brk_fill=int(brk_w*brk_ratio)
        if brk_fill>0: pygame.draw.rect(surf,RED,(pbx+pbw-brk_fill,pby,brk_fill,pbh))
        pygame.draw.line(surf,GRAY,(pbx+out_w,pby),(pbx+out_w,pby+pbh),2)

        # ════════════════════════════════════════════
        # 左右列橙色面板 (无斜纹装饰)
        # ════════════════════════════════════════════
        for side in ['L','R']:
            px=0 if side=='L' else W-panel_w
            pygame.draw.rect(surf,PANEL,(px,cy,panel_w,ch))
            seg=ch//3
            for i in range(1,3):
                y=cy+i*seg
                pygame.draw.line(surf,PANEL_D,(px+12,y),(px+panel_w-12,y),2)

        # ── 左列: BAT Temp / SOC / Indicator ──
        lx=0; pd=26; seg=ch//3
        y0=cy
        # BAT Temp
        txt(surf,"BAT TEMP",24,GRAY,lx+pd,y0+34,align='l')
        tc=GREEN if d.mtr_temp<60 else (YELLOW if d.mtr_temp<80 else RED)
        bbw=panel_w-pd*2; bby=y0+seg//2-16; bbh=32
        pygame.draw.rect(surf,DARK,(lx+pd,bby,bbw,bbh))
        pygame.draw.rect(surf,tc,(lx+pd,bby,int(bbw*min(1,d.mtr_temp/120)),bbh))
        txt(surf,f"{int(d.mtr_temp)} C",46,WHITE,lx+panel_w//2,y0+seg-44,MONO)
        # SOC
        y1=y0+seg
        txt(surf,"SOC",24,GRAY,lx+pd,y1+34,align='l')
        sc=GREEN if d.soc>50 else (YELLOW if d.soc>20 else RED)
        bby=y1+seg//2-18; bbh=36
        pygame.draw.rect(surf,DARK,(lx+pd,bby,bbw,bbh))
        pygame.draw.rect(surf,sc,(lx+pd,bby,int(bbw*min(1,d.soc/100)),bbh))
        txt(surf,f"{int(d.soc)}%",62,sc,lx+panel_w//2,y1+seg-48,MONO)
        # Indicator
        y2=y1+seg
        txt(surf,"STATUS",24,GRAY,lx+pd,y2+34,align='l')
        lights=[("HV",d.hv_ready,GREEN),("MCU",d.mcu_rdy,GREEN),("PRCHG",d.prchg,CYAN)]
        n=len(lights); sp=panel_w//(n+1)
        for i,(lbl,on,col) in enumerate(lights):
            lcx=lx+sp*(i+1)
            self.light(surf,lcx,y2+seg//2,on,col)
            txt(surf,lbl,22,WHITE if on else GRAY,lcx,y2+seg//2+32)

        # ── 右列: INV Temp / TC State / Indicator ──
        rx=W-panel_w
        # INV Temp
        txt(surf,"INV TEMP",24,GRAY,rx+pd,y0+34,align='l')
        tc2=GREEN if d.mcu_temp<60 else (YELLOW if d.mcu_temp<80 else RED)
        pygame.draw.rect(surf,DARK,(rx+pd,y0+seg//2-16,bbw,bbh))
        pygame.draw.rect(surf,tc2,(rx+pd,y0+seg//2-16,int(bbw*min(1,d.mcu_temp/120)),bbh))
        txt(surf,f"{int(d.mcu_temp)} C",46,WHITE,rx+panel_w//2,y0+seg-44,MONO)
        # TC State
        y1=cy+seg
        txt(surf,"TC STATE",24,GRAY,rx+pd,y1+34,align='l')
        tcol=GREEN if d.tc_on else RED
        txt(surf,"ON" if d.tc_on else "OFF",66,tcol,rx+panel_w//2,y1+seg//2,MONO)
        txt(surf,"TRACTION CONTROL",20,GRAY,rx+panel_w//2,y1+seg-36)
        # FAULTS (底部 8 故障灯移上来, 两排 4x2)
        y2=cy+seg*2
        txt(surf,"FAULTS",24,GRAY,rx+pd,y2+34,align='l')
        flts=[(lbl,getattr(d,attr)) for lbl,attr in FLTS]
        for i,(lbl,on) in enumerate(flts):
            row=i//4; col=i%4
            lcx=rx+panel_w*(col+1)//5
            lcy=y2+int(seg*0.36) if row==0 else y2+int(seg*0.64)
            self.light(surf,lcx,lcy,on,RED,r=9)
            txt(surf,lbl,18,RED if on else GRAY,lcx,lcy+28)

        # ════════════════════════════════════════════
        # 中列白色框: 计时 / 赛段 / 速度 / G力球
        # ════════════════════════════════════════════
        # WHITE SPEED BOX
        pygame.draw.rect(surf,WHITE,(box_x,cy,box_w,ch))
        pygame.draw.rect(surf,ORANGE,(box_x,cy,box_w,5))
        pygame.draw.rect(surf,BLACK,(box_x,cy,5,ch))
        pygame.draw.rect(surf,BLACK,(box_x+box_w-5,cy,5,ch))

        mm=int(d.lap//60); ss=int(d.lap%60); ms=int((d.lap-int(d.lap))*1000)
        txt(surf,f"{mm:02d}:{ss:02d}.{ms:03d}",72,BLACK,box_x+box_w//2,cy+45,MONO)

        sh=28; sw_=150; sg=6
        st=sw_*3+sg*2; sx_=box_x+(box_w-st)//2; sy_=cy+80
        for i,(val,best) in enumerate([
            (d.sector1,d.s1_ok),(d.sector2,d.s2_ok),(d.sector3,d.s3_ok)]):
            sxx=sx_+i*(sw_+sg)
            col=SECT_P if best else SECT_Y
            pygame.draw.rect(surf,col,(sxx,sy_,sw_,sh))
            txt(surf,f"S{i+1}  {val:.2f}",20,BLACK,sxx+sw_//2,sy_+sh//2,MONO)

        # 瞬时功率条 (LVGL 风格: 暗底+青填充+黄标记线, 移入白色框)
        pbx2=box_x+20; pby2=cy+122; pbw2=box_w-40; pbh2=30
        pygame.draw.rect(surf,DARK,(pbx2,pby2,pbw2,pbh2))
        pr=min(1.0,d.kw/150.0)
        if pr>0: pygame.draw.rect(surf,CYAN,(pbx2,pby2,int(pbw2*pr),pbh2))
        mx2=pbx2+int(pbw2*0.5)-2
        pygame.draw.rect(surf,YELLOW,(mx2,pby2,4,pbh2))

        spd_cy=cy+ch//2+30
        txt(surf,f"{int(d.speed_kmh)}",200,BLACK,box_x+box_w//2,spd_cy-30,MONO)
        txt(surf,"km/h",30,GRAY,box_x+box_w//2,spd_cy+80)

        gs=140; gcx=box_x+box_w//2; gcy=cy+ch-gs//2-30
        pygame.draw.circle(surf,(0xD0,0xD0,0xD0),(gcx,gcy),gs//2)
        pygame.draw.circle(surf,GRAY,(gcx,gcy),gs//2,2)
        pygame.draw.line(surf,GRAY,(gcx-gs//2,gcy),(gcx+gs//2,gcy),1)
        pygame.draw.line(surf,GRAY,(gcx,gcy-gs//2),(gcx,gcy+gs//2),1)
        pygame.draw.circle(surf,GRAY,(gcx,gcy),gs//4,1)
        mo=gs//2-16
        bx2=gcx+int(d.gx*mo); by2=gcy+int(d.gy*mo)
        bx2=max(gcx-mo,min(gcx+mo,bx2)); by2=max(gcy-mo,min(gcy+mo,by2))
        pygame.draw.circle(surf,RED,(bx2,by2),12)
        pygame.draw.circle(surf,WHITE,(bx2,by2),12,2)
        txt(surf,f"{math.sqrt(d.gx**2+d.gy**2):.1f}g",20,GRAY,gcx,gcy+gs//2+16,MONO)

        # ── 底部 (仅状态标签) ──
        txt(surf,"DEMO" if self.demo else "LIVE",14,GRAY,W//2,H-4)
        pygame.display.flip()

    def run(self):
        frame=0
        snap_frames=int(os.environ.get("SNAP_FRAMES","0"))  # >0 时自动退出
        while self.running:
            self.handle();self.update();self.draw()
            if frame==3:
                p=os.path.join(os.path.dirname(__file__) or ".","dashboard_snapshot_v24.png")
                pygame.image.save(self.screen,p);print(f"[SNAPSHOT] {p}")
            frame+=1
            if snap_frames and frame>=snap_frames:
                print("[DONE]"); break
            clock.tick(FPS)
        pygame.quit();sys.exit()

if __name__=="__main__":
    screen=pygame.display.set_mode((W,H))
    pygame.display.set_caption("FS Dashboard v24")
    Dashboard(screen,DashData()).run()
