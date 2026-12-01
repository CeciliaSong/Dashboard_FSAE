# UNNC Speeduck — 仪表盘与遥测

UNNC Speeduck 电动方程式赛车的车载仪表盘固件和遥测系统。

| 目录 | 内容 |
|---|---|
| `Dashboard/` | 车载仪表盘（树莓派，C++，读 can0）。编译：在树莓派上进入 `Dashboard/` 运行 `make`。说明见 `交接说明.md`、`CAN_README.md`、`HARDWARE_SUMMARY.md`、`TESTBENCH_GUIDE.md`、`LAP_TIMER_GUIDE.md` |
| `telemetry/` | 遥测：树莓派录 CAN 日志并经 4G 上推 → Cloudflare 中转 → 网页实时查看、回放、下载日志。部署步骤见 `telemetry/README.md` |

`Dashboard/telemetry-v25.html`、`telemetry_server.py`、`telemetry_send.py`（说明见 `TELEMETRY_BACKEND.md`）是早期按“自租服务器”方案做的遥测版本，现在由 `telemetry/` 取代，保留作参考。

部署遥测需要的两个密钥（`CAR_TOKEN`、`CONTROL_KEY`）只存在 Cloudflare 和车上，**不要提交到这个仓库**。
