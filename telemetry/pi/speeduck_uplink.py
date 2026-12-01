#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Speeduck 遥测上传
=================
读 can0 → 解码成网页字段 → 经 4G 用 WebSocket 推到 Cloudflare 中转；
同时把 speeduck_canlog.py 录完的日志（outbox/*.log.gz）上传到服务器。

- 回报率（每秒推几次）可以在网页设置里改，服务器会把指令转给这里；改完记在 state.json
- 电芯电压/温度数组每秒只发一次，其余字段按回报率发，省 4G 流量
- 断网时只丢实时数据，不影响本地录日志；网络恢复后自动重连、补传日志
- 回答服务器的 ping，网页据此算出“车 → 服务器 → 网页”的延迟，不依赖车上的时钟

用法：
  python3 speeduck_uplink.py --server https://speeduck-telemetry.<账号>.workers.dev --token <CAR_TOKEN>
  台架测试（不接车，用日志回放）：
  python3 speeduck_uplink.py --server ... --token ... --replay some.log.gz --speed 1
配置也可以写在 /etc/speeduck/uplink.json：{"server": "...", "token": "..."}
"""
from __future__ import annotations

import argparse
import asyncio
import json
import os
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cancore import CarDecoder, iter_candump, open_can, parse_raw  # noqa: E402

try:
    import websockets
except ImportError:
    sys.exit("缺少 websockets：sudo apt install python3-websockets")

VERSION = "1.0"
RATES = (1, 2, 5, 10)


class Uplink:
    def __init__(self, a):
        self.a = a
        self.dec = CarDecoder(a.kmh_per_rpm)
        self.ws = None
        self.rx = 0
        self.rx_rate = 0
        self.state_path = os.path.join(a.logdir, "state.json")
        self.report_hz = self._load_rate()
        base = a.server.rstrip("/")
        self.http_base = base.replace("wss://", "https://").replace("ws://", "http://")
        self.ws_url = self.http_base.replace("https://", "wss://").replace("http://", "ws://") + \
            "/ws/car?" + urllib.parse.urlencode({"token": a.token})

    # ── 回报率 ──
    def _load_rate(self) -> int:
        try:
            with open(self.state_path) as f:
                hz = int(json.load(f).get("report_hz", self.a.rate))
                return hz if hz in RATES else self.a.rate
        except (OSError, ValueError):
            return self.a.rate

    def _save_rate(self) -> None:
        try:
            os.makedirs(os.path.dirname(self.state_path), exist_ok=True)
            with open(self.state_path, "w") as f:
                json.dump({"report_hz": self.report_hz}, f)
        except OSError:
            pass

    # ── 读 CAN ──
    async def read_can(self):
        loop = asyncio.get_running_loop()
        while True:
            try:
                sock = open_can(self.a.channel)
                sock.setblocking(False)
                print(f"已打开 {self.a.channel}", flush=True)
                while True:
                    fr = parse_raw(await loop.sock_recv(sock, 16))
                    if fr and self.dec.apply(time.time(), fr[0], fr[1]):
                        self.rx += 1
            except OSError as e:
                print(f"CAN 读取出错：{e}，3 秒后重试", file=sys.stderr, flush=True)
                await asyncio.sleep(3)

    async def read_replay(self):
        """按原始时间间隔（可加速）把日志里的帧喂给解码器，时间换成现在。"""
        while True:
            t0 = None
            start = time.time()
            for ts, can_id, data, _ext in iter_candump(self.a.replay):
                t0 = ts if t0 is None else t0
                wait = start + (ts - t0) / self.a.speed - time.time()
                if wait > 0:
                    await asyncio.sleep(wait)
                if self.dec.apply(time.time(), can_id, data):
                    self.rx += 1
            print("回放结束，从头再来", flush=True)
            if not self.a.loop:
                return

    async def count_rate(self):
        while True:
            await asyncio.sleep(1)
            self.rx_rate, self.rx = self.rx, 0

    # ── 推送 ──
    def current_log(self):
        try:
            with open(os.path.join(self.a.logdir, "current.json")) as f:
                return json.load(f)
        except (OSError, ValueError):
            return None

    async def send_loop(self):
        last_cells = 0.0
        while True:
            await asyncio.sleep(1 / self.report_hz)
            if not self.ws:
                continue
            now = time.time()
            cells = now - last_cells >= 1.0
            snap = self.dec.snapshot(now, with_cells=cells)
            if cells:
                last_cells = now
            snap.update(rx_rate=self.rx_rate, report_hz=self.report_hz, log=self.current_log())
            try:
                await self.ws.send(json.dumps({"t": "f", "d": snap}, separators=(",", ":"), ensure_ascii=False))
            except Exception:  # noqa: BLE001 — 连接断了由 connect_loop 处理
                pass

    async def handle(self, msg: str):
        m = json.loads(msg)
        if m.get("t") == "ping":
            await self.ws.send(json.dumps({"t": "pong", "id": m.get("id")}))
        elif m.get("t") == "cmd":
            cmd = m.get("cmd") or {}
            ok = False
            if cmd.get("type") == "set_report_rate" and int(cmd.get("hz", 0)) in RATES:
                self.report_hz = int(cmd["hz"])
                self._save_rate()
                ok = True
                print(f"回报率改为 {self.report_hz} Hz", flush=True)
            await self.ws.send(json.dumps({"t": "ack", "id": m.get("id"), "ok": ok, "report_hz": self.report_hz}))

    async def connect_loop(self):
        backoff = 1
        while True:
            try:
                async with websockets.connect(self.ws_url, ping_interval=15, ping_timeout=20,
                                              open_timeout=20, max_size=1 << 20) as ws:
                    self.ws = ws
                    backoff = 1
                    print("已连上服务器", flush=True)
                    await ws.send(json.dumps({"t": "hello", "version": VERSION, "report_hz": self.report_hz}))
                    async for msg in ws:
                        try:
                            await self.handle(msg)
                        except (ValueError, TypeError):
                            pass
            except Exception as e:  # noqa: BLE001
                print(f"服务器连接断开：{e}；{backoff} 秒后重连", file=sys.stderr, flush=True)
            self.ws = None
            await asyncio.sleep(backoff)
            backoff = min(backoff * 2, 30)

    # ── 上传日志 ──
    def _upload(self, path: str) -> bool:
        name = os.path.basename(path)
        meta = {}
        try:
            with open(path + ".json") as f:
                meta = json.load(f)
        except (OSError, ValueError):
            pass
        q = urllib.parse.urlencode({k: meta[k] for k in ("start", "seconds", "frames") if k in meta})
        with open(path, "rb") as f:
            body = f.read()
        req = urllib.request.Request(f"{self.http_base}/api/logs/{urllib.parse.quote(name)}?{q}", data=body, method="PUT",
                                     headers={"Authorization": f"Bearer {self.a.token}", "Content-Type": "application/gzip"})
        try:
            with urllib.request.urlopen(req, timeout=120) as r:
                return 200 <= r.status < 300
        except urllib.error.HTTPError as e:
            print(f"上传 {name} 被拒：{e.code} {e.read()[:200]!r}", file=sys.stderr, flush=True)
            return e.code == 409          # 服务器已有同名文件，也算传完
        except (urllib.error.URLError, OSError) as e:
            print(f"上传 {name} 失败：{e}", file=sys.stderr, flush=True)
            return False

    async def upload_loop(self):
        outbox, sent = os.path.join(self.a.logdir, "outbox"), os.path.join(self.a.logdir, "sent")
        os.makedirs(sent, exist_ok=True)
        while True:
            await asyncio.sleep(10)
            if not self.ws or not os.path.isdir(outbox):
                continue
            for name in sorted(os.listdir(outbox)):
                if not name.endswith(".log.gz"):
                    continue
                path = os.path.join(outbox, name)
                if await asyncio.to_thread(self._upload, path):
                    os.replace(path, os.path.join(sent, name))
                    if os.path.exists(path + ".json"):
                        os.replace(path + ".json", os.path.join(sent, name + ".json"))
                    print(f"已上传 {name}", flush=True)
                else:
                    break

    async def run(self):
        tasks = [self.connect_loop(), self.send_loop(), self.count_rate(), self.upload_loop(),
                 self.read_replay() if self.a.replay else self.read_can()]
        await asyncio.gather(*tasks)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--config", default="/etc/speeduck/uplink.json")
    ap.add_argument("--server")
    ap.add_argument("--token")
    ap.add_argument("--channel", default="can0")
    ap.add_argument("--logdir", default="/var/lib/speeduck/logs")
    ap.add_argument("--rate", type=int, default=2, choices=RATES, help="默认回报率（Hz），网页改过后以网页为准")
    ap.add_argument("--kmh-per-rpm", type=float, default=0.012)
    ap.add_argument("--replay", help="台架测试：用 candump 日志代替 can0")
    ap.add_argument("--speed", type=float, default=1.0, help="回放倍速")
    ap.add_argument("--loop", action="store_true", help="回放完从头再来")
    a = ap.parse_args()
    try:
        with open(a.config) as f:
            for k, v in json.load(f).items():
                if getattr(a, k.replace("-", "_"), None) in (None, ap.get_default(k.replace("-", "_"))):
                    setattr(a, k.replace("-", "_"), v)
    except (OSError, ValueError):
        pass
    if not a.server or not a.token:
        sys.exit("需要 --server 和 --token（或写在 /etc/speeduck/uplink.json）")
    asyncio.run(Uplink(a).run())


if __name__ == "__main__":
    main()
