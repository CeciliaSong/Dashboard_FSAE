# Speeduck 遥测 HTTP 联调

后端和模拟发送器仅使用 Python 3.10+ 标准库。后端所在目录需包含 `telemetry_server.py` 和 `telemetry-v25.html`。Pi 只需复制 `telemetry_send.py`，运行时无需 CAN HAT。

## 在接收端启动后端

同一台电脑上联调时，可省略 `--bind 0.0.0.0`。让 Pi 从另一台设备连接时，使用下面的局域网方式。示例中的口令须改成自己的值，上传令牌至少 16 个字符。

Windows PowerShell

```powershell
$env:SPEEDUCK_UPLOAD_TOKEN = 'replace-with-a-long-random-upload-token'
$env:SPEEDUCK_VIEW_PASSWORD = 'replace-with-a-viewer-password'
python telemetry_server.py --bind 0.0.0.0 --port 8080
```

Linux 或 macOS

```bash
export SPEEDUCK_UPLOAD_TOKEN='replace-with-a-long-random-upload-token'
export SPEEDUCK_VIEW_PASSWORD='replace-with-a-viewer-password'
python3 telemetry_server.py --bind 0.0.0.0 --port 8080
```

浏览器访问 `http://接收端局域网IP:8080/`。用户名为 `viewer`，密码为 `SPEEDUCK_VIEW_PASSWORD`。首次打开时会显示「等待车端」。如果 Pi 和接收端在同一网络却连不上，先检查接收端防火墙是否允许该局域网访问 TCP 8080。

## 从 Pi 模拟发包

把下面的 `192.168.1.20` 换成接收端的实际局域网 IP。测试用的上传令牌与接收端保持一致。

```bash
curl -i http://192.168.1.20:8080/healthz
export SPEEDUCK_UPLOAD_TOKEN='replace-with-a-long-random-upload-token'
python3 telemetry_send.py http://192.168.1.20:8080 --count 10
```

健康检查应返回 `HTTP 200`。发送器每收到一个 `HTTP 201`，说明云端或本机接收端已保存一条新样本。省略 `--count 10` 可持续发送，按 Ctrl+C 停止。网页会显示收到的遥测，约 5 秒没有新样本时显示离线并保留最后一帧。

## 上传一份 CAN 日志

```bash
python3 telemetry_send.py http://192.168.1.20:8080 --log ./can0.log
```

上传接口按 SHA-256 校验文件并去重。网页的「回放 → 服务器上的日志」会刷新列表。下载后可以用「选择日志文件」回放，支持带时间戳的 candump 文件、已有仪表 CSV，以及这些格式的 `.gz` 文件。可用 `--log-start-ms` 和 `--log-seconds` 填写真实开始时间和时长。默认数据存放在 `telemetry-data/`，可用 `--data-dir` 指定持久化目录。

## 放到腾讯云后

使用反向代理在已准备好的域名上提供 HTTPS，后端可保持监听 `127.0.0.1:8080`。代理需对 `/api/live` 关闭响应缓冲，并允许日志上传所需的请求大小。Pi 将命令里的地址改为 `https://你的域名`。普通 HTTP 和示例口令只用于可信局域网联调。

当前首版是单车接收服务。车端用 `POST /api/telemetry` 发送 JSON，必需字段为 `vehicle_id`、`session_id`、`seq`、`host_ts`（Unix 毫秒）和 `data_alive`（布尔值）。浏览器通过 `/api/live` 接收最新样本。接收端持久化样本和日志，目前提供实时显示与原始文件下载，圈速仍保存在浏览器。真实 SocketCAN 采集、自动补传、云端共享圈点和腾讯云部署留待实机接入。
