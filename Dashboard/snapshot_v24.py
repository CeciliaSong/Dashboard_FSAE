#!/usr/bin/env python3
"""Headless snapshot renderer for dashboard_v24.py (no display window needed)."""
import os, sys
os.environ.setdefault('SDL_VIDEODRIVER', 'dummy')
os.environ.setdefault('SDL_AUDIODRIVER', 'dummy')

import pygame
pygame.init()

import dashboard_v24 as m

# patch: draw() calls pygame.display.flip() — make it a no-op (no window)
pygame.display.flip = lambda: None

d = m.DashData()
surf = pygame.Surface((m.W, m.H))
db = m.Dashboard(surf, d)

# 快速模拟 300 帧 (~5s) 让数据进入有趣状态, 再绘制一次拍快照
for _ in range(300):
    db.update()

db.draw()
pygame.image.save(surf, 'dashboard_snapshot_v24.png')
print('[SNAPSHOT] dashboard_snapshot_v24.png')
pygame.quit()
