#!/usr/bin/env python3
"""
FS Dashboard — Formula Student EV
F1-inspired, 1920×1080, Pygame.
Narrow white box, wide green panels, equal gaps.
"""

import pygame, sys, math, os

pygame.init()
W, H = 1920, 1080
FPS = 60
clock = pygame.time.Clock()

# ─── Palette ─────────────────────────────────────────────────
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
        self.brake_pressure=0.0  # bar (刹车压力)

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
            d.brake_pressure=20+15*abs(math.sin(t*0.45))  # 20-35 bar 模拟
        d.update()

    def draw(self):
        surf=self.screen; d=self.d
        surf.fill(BLACK)

        # ── LAYOUT (all gaps equal) ──
        G = 14          # uniform gap
        TOP = 88        # top bar height
        BOT = 140       # bottom area (fault + SOC)
        panel_w = 180   # side panel width (WIDER)
        cy = TOP + G    # content top
        ch = H - TOP - BOT - G*2  # content height

        # Content area between panels
        cx = panel_w + G
        cw = W - panel_w*2 - G*2

        # Component widths (NARROW box, equal RPM & info)
        rpm_w  = int(cw * 0.22)
        eng_w  = int(cw * 0.06)
        info_w = int(cw * 0.22)
        box_w  = cw - rpm_w - eng_w*2 - info_w - G*4  # remaining for box (NARROW)

        # Horizontal positions (equal gaps)
        rpm_x  = cx
        eL_x   = rpm_x + rpm_w + G
        box_x  = eL_x + eng_w + G
        eR_x   = box_x + box_w + G
        info_x = eR_x + eng_w + G

        # ── SIDE PANELS (green, WIDE) ──
        for side in ['L','R']:
            px=0 if side=='L' else W-panel_w
            pygame.draw.rect(surf,GREEN,(px,cy,panel_w,ch))
            for off in range(-ch,panel_w,16):
                if side=='L': xs,ys,dx,dy=max(0,off),max(0,-off),1,1
                else: xs,ys,dx,dy=panel_w-1-max(0,off),max(0,-off),-1,1
                while 0<=xs<panel_w and 0<=ys<ch:
                    for dd in range(3):
                        for ee in range(3):
                            tx,ty=px+xs+dd,cy+ys+ee
                            if 0<=tx<W and 0<=ty<H:
                                surf.set_at((tx,ty),(0x00,0x60,0x18))
                    xs+=dx; ys+=dy

        # ── TOP BAR (temps touch corners, taller) ──
        bar_h=30; bar_w=500  # temp bar width (VERY wide to touch corners)
        
        # BAT: top-left corner (x=0)
        bx=0; by=G
        tc=GREEN if d.mtr_temp<60 else (YELLOW if d.mtr_temp<80 else RED)
        pygame.draw.rect(surf,DARK,(bx,by,bar_w,bar_h))
        pygame.draw.rect(surf,tc,(bx,by,int(bar_w*min(1,d.mtr_temp/120)),bar_h))
        txt(surf,f"BAT  {int(d.mtr_temp)} C",26,WHITE,bx+10,by+bar_h+14,align='l')

        # INV: top-right corner (x=W-bar_w)
        ix=W-bar_w
        tc2=GREEN if d.mcu_temp<60 else (YELLOW if d.mcu_temp<80 else RED)
        pygame.draw.rect(surf,DARK,(ix,by,bar_w,bar_h))
        pygame.draw.rect(surf,tc2,(ix,by,int(bar_w*min(1,d.mcu_temp/120)),bar_h))
        txt(surf,f"INV  {int(d.mcu_temp)} C",26,WHITE,ix+bar_w-10,by+bar_h+14,align='r')

        # Status (centre, between temp bars)
        stats=[("HV READY",d.hv_ready,GREEN),("MCU RDY",d.mcu_rdy,GREEN),("PRECHG",d.prchg,CYAN)]
        sw=420; sx=(W-sw)//2
        for i,(lbl,on,col) in enumerate(stats):
            scx=sx+i*(sw//3)+sw//6
            if on:
                for rr in range(18,4,-4):
                    g=pygame.Surface((rr*2,rr*2),pygame.SRCALPHA)
                    pygame.draw.circle(g,(*col,max(10,90-rr*5)),(rr,rr),rr)
                    surf.blit(g,(scx-rr,by+10-rr))
            pygame.draw.circle(surf,col if on else DARK,(scx,by+10),8)
            if on: pygame.draw.circle(surf,WHITE,(scx,by+10),8,2)
            txt(surf,lbl,20,WHITE if on else GRAY,scx,by+bar_h+6)

        # ── RPM (vertical, left) — 0-4k, redline zone at top ──
        pygame.draw.rect(surf,DARK,(rpm_x,cy,rpm_w,ch))
        pygame.draw.rect(surf,GREEN,(rpm_x,cy,rpm_w,3))
        txt(surf,f"{int(abs(d.speed_rpm))}",34,WHITE,rpm_x+rpm_w//2,cy+30,MONO)
        txt(surf,"RPM",20,GRAY,rpm_x+rpm_w//2,cy+65)
        bx_=rpm_x+10; by_=cy+95; bw_=rpm_w-20; bh_=ch-130
        MAX_RPM = 4000.0  # redline at 4k
        ratio=min(1.0,abs(d.speed_rpm)/MAX_RPM)
        # Redline zone (top 10% = above 3.6k, like car tachometer)
        red_y = by_ + int(bh_*0.90)
        pygame.draw.rect(surf,(0x40,0,0),(bx_,red_y,bw_,by_+bh_-red_y))
        ac=GREEN if ratio<0.9 else RED
        pygame.draw.rect(surf,DARK,(bx_,by_,bw_,bh_))
        fh_=int(bh_*ratio)
        if fh_>0: pygame.draw.rect(surf,ac,(bx_,by_+bh_-fh_,bw_,fh_))
        txt(surf,"4k",12,GRAY,rpm_x+rpm_w//2,by_-4,MONO)
        txt(surf,"0",12,GRAY,rpm_x+rpm_w//2,by_+bh_+14,MONO)

        # ── ENERGY BARS (LVGL style: dark bg, blue fill, yellow marker) ──
        for ex in [eL_x,eR_x]:
            pygame.draw.rect(surf,DARK,(ex,cy,eng_w,ch))
            bar_h=int(ch*55/100)
            if bar_h>0: pygame.draw.rect(surf,CYAN,(ex,cy+ch-bar_h,eng_w,bar_h))
            my=cy+ch-int(ch*50/100)-2
            pygame.draw.rect(surf,YELLOW,(ex,my,eng_w,4))

        # ── INFO (vertical, right) ──
        pygame.draw.rect(surf,DARK,(info_x,cy,info_w,ch))
        pygame.draw.rect(surf,GREEN,(info_x,cy,info_w,3))
        items=[("VOLTS",f"{int(d.vdc)}","V",CYAN),
               ("AMPS",f"{int(abs(d.idc))}","A",GREEN),
               ("POWER",f"{d.kw:.1f}","kW",WHITE),
               ("BRAKE",f"{d.brake_pressure:.0f}","bar",RED)]
        ih=ch//len(items)
        for i,(lbl,val,unit,col) in enumerate(items):
            iy=cy+i*ih+ih//2
            txt(surf,val,60,col,info_x+info_w//2-10,iy-16,MONO)
            txt(surf,unit,26,col,info_x+info_w//2+80,iy-16,MONO,align='l')
            txt(surf,lbl,26,GRAY,info_x+info_w//2,iy+34)
            if i<len(items)-1:
                pygame.draw.line(surf,(0x40,0x40,0x40),
                                 (info_x+20,iy+ih//2),(info_x+info_w-20,iy+ih//2))

        # ── WHITE SPEED BOX (NARROW) ──
        pygame.draw.rect(surf,WHITE,(box_x,cy,box_w,ch))
        # Orange top line — same width as visible white area (inside black edges)
        pygame.draw.rect(surf,ORANGE,(box_x,cy,box_w,5))
        pygame.draw.rect(surf,BLACK,(box_x,cy,5,ch))
        pygame.draw.rect(surf,BLACK,(box_x+box_w-5,cy,5,ch))

        # Timer (HUGE)
        mm=int(d.lap//60); ss=int(d.lap%60); ms=int((d.lap-int(d.lap))*1000)
        txt(surf,f"{mm:02d}:{ss:02d}.{ms:03d}",72,BLACK,box_x+box_w//2,cy+45,MONO)

        # Sectors (below timer)
        sh=28; sw_=150; sg=6
        st=sw_*3+sg*2; sx_=box_x+(box_w-st)//2; sy_=cy+80
        for i,(val,best) in enumerate([
            (d.sector1,d.s1_ok),(d.sector2,d.s2_ok),(d.sector3,d.s3_ok)]):
            sxx=sx_+i*(sw_+sg)
            col=SECT_P if best else SECT_Y
            pygame.draw.rect(surf,col,(sxx,sy_,sw_,sh))
            txt(surf,f"S{i+1}  {val:.2f}",20,BLACK,sxx+sw_//2,sy_+sh//2,MONO)

        # Speed (HUGE)
        spd_cy=cy+ch//2+30
        txt(surf,f"{int(d.speed_kmh)}",200,BLACK,box_x+box_w//2,spd_cy-30,MONO)
        txt(surf,"km/h",30,GRAY,box_x+box_w//2,spd_cy+80)

        # Power bars (inside white box: 75% output / 25% braking, divided)
        pad=18; pbw=38; pbh=ch-pad*2; pby=cy+pad
        split_y = pby + int(pbh*0.75)  # divider at 75% (top 25% = braking)
        out_pct = 0.50  # 50% output shown for now
        brk_pct = 0.0   # no braking now
        for pdx in [box_x+pad,box_x+box_w-pbw-pad]:
            # Background
            pygame.draw.rect(surf,DARK,(pdx,pby,pbw,pbh))
            # Output zone fill (bottom 75%, GREEN/LIME)
            out_h = int(pbh*0.75)
            fh_out = int(out_h*out_pct/0.75)
            if fh_out>0:
                pygame.draw.rect(surf,LIME,(pdx,pby+out_h-fh_out,pbw,fh_out))
            # Braking zone fill (top 25%, RED)
            brk_h = int(pbh*0.25)
            fh_brk = int(brk_h*brk_pct/0.25)
            if fh_brk>0:
                pygame.draw.rect(surf,RED,(pdx,pby,pbw,fh_brk))
            # Divider line at 75%
            pygame.draw.line(surf,GRAY,(pdx,split_y),(pdx+pbw,split_y),2)

        # G-force ball (LARGER, moved up)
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

        # ── FAULT BAR (slightly higher) ──
        ft_y=H-BOT+G-14; ft_x=panel_w+G; ft_w=W-panel_w*2-G*2
        n=len(FLTS); iw=ft_w//n
        for i,(lbl,attr) in enumerate(FLTS):
            on=getattr(d,attr); ftx=ft_x+i*iw+iw//2
            if on: pygame.draw.rect(surf,(0x40,0,0),(ft_x+i*iw+2,ft_y+2,iw-4,50))
            c=RED if on else DARK
            pygame.draw.circle(surf,c,(ftx,ft_y+25),12)
            if on:
                for gr in range(24,4,-4):
                    g=pygame.Surface((gr*2,gr*2),pygame.SRCALPHA)
                    pygame.draw.circle(g,(255,0,0,max(15,80-gr*5)),(gr,gr),gr)
                    surf.blit(g,(ftx-gr,ft_y+25-gr))
            txt(surf,lbl,20,RED if on else GRAY,ftx,ft_y+48)

        # ── SOC BAR (full width, symmetric, NARROWER bars) ──
        soc_y=H-68
        pygame.draw.line(surf,ORANGE,(0,soc_y),(W,soc_y),3)
        bar_h=28; bar_y=soc_y+20
        sc=GREEN if d.soc>50 else (YELLOW if d.soc>20 else RED)
        max_bw=W//2-160; bw=int(max_bw*d.soc/100)
        pygame.draw.rect(surf,DARK,(0,bar_y,max_bw,bar_h))
        if bw>0: pygame.draw.rect(surf,sc,(0,bar_y,bw,bar_h))
        pygame.draw.rect(surf,DARK,(W-max_bw,bar_y,max_bw,bar_h))
        if bw>0: pygame.draw.rect(surf,sc,(W-bw,bar_y,bw,bar_h))
        txt(surf,f"{int(d.soc)}%",56,sc,W//2,soc_y+34,MONO)

        txt(surf,"DEMO" if self.demo else "LIVE",14,GRAY,W//2,H-4)
        pygame.display.flip()

    def run(self):
        frame=0
        while self.running:
            self.handle();self.update();self.draw()
            if frame==3:
                p=os.path.join(os.path.dirname(__file__) or ".","dashboard_snapshot.png")
                pygame.image.save(self.screen,p);print(f"[SNAPSHOT] {p}")
            frame+=1;clock.tick(FPS)
        pygame.quit();sys.exit()

if __name__=="__main__":
    screen=pygame.display.set_mode((W,H))
    pygame.display.set_caption("FS Dashboard")
    Dashboard(screen,DashData()).run()
