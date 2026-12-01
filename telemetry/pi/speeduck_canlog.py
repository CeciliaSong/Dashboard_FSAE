#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Speeduck CAN 记录
=================
开机自动运行，把 can0 上的所有报文按 candump 格式录下来，不依赖网络。

- 每 15 分钟（或 64 MB）换一个文件，文件名 can0_YYYYMMDD_HHMMSS.log
- 每秒落盘一次，突然断电最多丢 1 秒
- 换文件时把上一个压缩成 .log.gz 放进 outbox/，由上传程序传到服务器
- 启动时会把上次断电留下的未压缩文件补压缩
- 当前文件的状态写在 current.json，上传程序据此在网页上显示“正在记录”
- 磁盘剩余空间不足时，先删已上传的旧文件
- 系统时间跳变（开机后联网对时）时另起一个文件，保证文件名和时间戳正确

用法：  python3 speeduck_canlog.py --dir /var/lib/speeduck/logs [--channel can0]
"""
from __future__ import annotations

import argparse
import gzip
import json
import os
import signal
import socket
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cancore import candump_line, open_can, parse_raw  # noqa: E402

ROTATE_S = 15 * 60
ROTATE_BYTES = 64 * 1024 * 1024
MIN_FREE_MB = 500


def gzip_to_outbox(path: str, outbox: str) -> None:
    """压缩到 outbox/，并在旁边写一个 .json 记录起止时间和帧数（上传时带给服务器）。"""
    dst = os.path.join(outbox, os.path.basename(path) + ".gz")
    tmp = dst + ".part"
    first = last = None
    n = 0
    with open(path, "rb") as fi, gzip.open(tmp, "wb", compresslevel=6) as fo:
        for line in fi:
            fo.write(line)
            if line.startswith(b"("):
                try:
                    ts = float(line[1:line.index(b")")])
                except ValueError:
                    continue
                first = ts if first is None else first
                last = ts
                n += 1
    with open(dst + ".json", "w") as mf:
        json.dump({"start": round((first or 0) * 1000), "seconds": round((last or 0) - (first or 0)), "frames": n}, mf)
    os.replace(tmp, dst)
    os.remove(path)


def free_mb(path: str) -> float:
    st = os.statvfs(path)
    return st.f_bavail * st.f_frsize / 1e6


def prune(root: str) -> None:
    """空间不够时按时间从旧到新删：先删 sent/ 里已上传的，再删 outbox/ 里未上传的。"""
    for sub in ("sent", "outbox"):
        d = os.path.join(root, sub)
        files = sorted(os.listdir(d)) if os.path.isdir(d) else []
        while files and free_mb(root) < MIN_FREE_MB:
            os.remove(os.path.join(d, files.pop(0)))


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dir", default="/var/lib/speeduck/logs")
    ap.add_argument("--channel", default="can0")
    a = ap.parse_args()

    root = a.dir
    live_dir, outbox = os.path.join(root, "live"), os.path.join(root, "outbox")
    for d in (live_dir, outbox, os.path.join(root, "sent")):
        os.makedirs(d, exist_ok=True)
    for name in sorted(os.listdir(live_dir)):           # 上次断电留下的
        if name.endswith(".log"):
            try:
                gzip_to_outbox(os.path.join(live_dir, name), outbox)
            except OSError as e:
                print(f"补压缩失败 {name}: {e}", file=sys.stderr)
    state_path = os.path.join(root, "current.json")

    stop = False

    def on_signal(*_):
        nonlocal stop
        stop = True
    signal.signal(signal.SIGTERM, on_signal)
    signal.signal(signal.SIGINT, on_signal)

    sock = None
    f = None
    path = ""
    opened = 0.0
    nbytes = 0
    nframes = 0
    last_flush = 0.0
    clock0 = time.time() - time.monotonic()   # 树莓派没有电池时钟，联网对时后时间会跳，跳了就另起一个文件

    def rotate():
        nonlocal f, path, opened, nbytes
        if f:
            f.close()
            if nbytes:
                gzip_to_outbox(path, outbox)
            else:
                os.remove(path)
        prune(root)
        opened = time.time()
        path = os.path.join(live_dir, time.strftime(f"{a.channel}_%Y%m%d_%H%M%S.log", time.localtime(opened)))
        f = open(path, "w", encoding="ascii", buffering=1 << 16)
        nbytes = 0

    while not stop:
        try:
            if sock is None:
                sock = open_can(a.channel)
                sock.settimeout(1.0)
                print(f"已打开 {a.channel}，记录到 {root}", flush=True)
            if f is None:
                rotate()
            try:
                raw = sock.recv(16)
                fr = parse_raw(raw)
                if fr:
                    line = candump_line(time.time(), a.channel, *fr)
                    f.write(line)
                    nbytes += len(line)
                    nframes += 1
            except socket.timeout:
                pass
            now = time.time()
            if now - last_flush >= 1.0:
                f.flush()
                os.fsync(f.fileno())
                last_flush = now
                tmp = state_path + ".tmp"
                with open(tmp, "w") as sf:
                    json.dump({"name": os.path.basename(path), "start": round(opened * 1000),
                               "seconds": round(now - opened), "mb": round(nbytes / 1e6, 2), "frames": nframes}, sf)
                os.replace(tmp, state_path)
            clock = now - time.monotonic()
            if abs(clock - clock0) > 30:
                print(f"系统时间跳变 {clock - clock0:+.0f} 秒，另起一个文件", flush=True)
                clock0 = clock
                rotate()
            elif now - opened >= ROTATE_S or nbytes >= ROTATE_BYTES:
                rotate()
        except OSError as e:            # can0 没起来 / 被拔掉：等一会儿重试，文件照常保留
            print(f"CAN 读取出错：{e}，3 秒后重试", file=sys.stderr, flush=True)
            if sock:
                sock.close()
                sock = None
            time.sleep(3)
    if f:
        f.close()
        if nbytes:
            gzip_to_outbox(path, outbox)
        else:
            os.remove(path)
    print("已停止", flush=True)


if __name__ == "__main__":
    main()
