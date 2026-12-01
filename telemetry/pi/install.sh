#!/bin/bash
# 在树莓派上运行。
#   只装 CAN 记录（服务器还没部署时）：     sudo ./install.sh
#   装 CAN 记录 + 上传到服务器：            sudo ./install.sh https://speeduck-telemetry.<子域名>.workers.dev <CAR_TOKEN>
#   以后服务器部署好了，再运行第二条即可开启上传。
set -e
cd "$(dirname "$0")"
SERVER="$1"; TOKEN="$2"
if [ "$(id -u)" != 0 ]; then echo "请用 sudo 运行"; exit 1; fi

echo "== 现状检查 =="
echo "系统：$(. /etc/os-release; echo "$PRETTY_NAME")，Python $(python3 --version 2>&1 | cut -d' ' -f2)"
if ip link show can0 >/dev/null 2>&1; then
  echo "can0：$(ip -details link show can0 | grep -o 'state [A-Z-]*' | head -1)，$(ip -details link show can0 | grep -o 'bitrate [0-9]*' | head -1)"
else
  echo "can0：没有找到（记录程序会每 3 秒重试，等 can0 起来后自动开始录）"
fi
echo "已有的 speeduck 服务："; systemctl list-unit-files 'speeduck*' --no-legend 2>/dev/null | sed 's/^/  /' || true
if pgrep -a candump >/dev/null; then echo "注意：已经有 candump 在运行："; pgrep -a candump | sed 's/^/  /'; fi
echo "可用空间：$(df -h /var | awk 'NR==2{print $4}')"

echo "== 安装 =="
install -d /opt/speeduck-telemetry /var/lib/speeduck/logs /etc/speeduck
install -m 644 cancore.py /opt/speeduck-telemetry/
install -m 755 speeduck_canlog.py speeduck_uplink.py /opt/speeduck-telemetry/
install -m 644 speeduck-canlog.service speeduck-uplink.service /etc/systemd/system/
systemctl daemon-reload
systemctl enable --now speeduck-canlog.service
echo "CAN 记录已开启（开机自动），日志在 /var/lib/speeduck/logs/"

if [ -n "$SERVER" ] && [ -n "$TOKEN" ]; then
  if ! python3 -c "import websockets" 2>/dev/null; then apt-get install -y python3-websockets; fi
  printf '{"server": "%s", "token": "%s"}\n' "$SERVER" "$TOKEN" > /etc/speeduck/uplink.json
  chmod 600 /etc/speeduck/uplink.json
  systemctl enable --now speeduck-uplink.service
  systemctl restart speeduck-uplink.service
  echo "上传已开启 → $SERVER"
else
  echo "没有给服务器地址，上传暂不开启。服务器部署好后运行：sudo ./install.sh <服务器地址> <CAR_TOKEN>"
fi

sleep 3
echo "== 运行情况 =="
systemctl --no-pager --lines=5 status speeduck-canlog.service | sed -n '1,3p;/已打开\|出错/p'
[ -f /var/lib/speeduck/logs/current.json ] && echo "正在录：$(cat /var/lib/speeduck/logs/current.json)"
echo "实时查看：journalctl -u speeduck-canlog -u speeduck-uplink -f"
