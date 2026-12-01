#!/usr/bin/env python3
"""Send simulated Speeduck telemetry and optionally a CAN log over HTTP(S)."""

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import sys
import time
from urllib.error import HTTPError, URLError
from urllib.parse import urlencode, urlsplit
from urllib.request import Request, urlopen
from uuid import uuid4


def sample(vehicle, session, seq, elapsed):
    speed = 32 + 16 * math.sin(elapsed / 5)
    cells = [round(3.7 + 0.013 * math.sin(i) - min(elapsed / 40000, .2), 3) for i in range(130)]
    temps = [35 + i % 4 for i in range(60)]
    return dict(vehicle_id=vehicle, session_id=session, seq=seq, host_ts=time.time_ns() // 1_000_000,
                data_alive=True, speed_kmh=speed, speed_rpm=speed / .012, torq=350,
                torque_request_permil=380, rx_rate=1200, pack_voltage=sum(cells),
                pack_current=25 + 18 * math.sin(elapsed / 3), soc=max(0, 63 - elapsed / 900),
                cell_v=cells, cell_t=temps, cell_v_min=round(min(cells) * 1000),
                bms_voltage_live=True, bms_max_temp=max(temps), bms_min_temp=min(temps),
                mtr_temp=55 + 4 * math.sin(elapsed / 13), mcu_temp=61 + 3 * math.sin(elapsed / 9),
                hv_ready=True, bms_state=5, bms_pos_rly=True, bms_neg_rly=True,
                alarm_level=0, bms_alarm_level=0)


def post(url, token, data, content_type):
    request = Request(url, data=data, headers={'Authorization': f'Bearer {token}', 'Content-Type': content_type})
    with urlopen(request, timeout=15) as response:
        return response.status, json.load(response)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('url', help='Base URL, e.g. http://192.168.1.20:8080')
    parser.add_argument('--vehicle-id', default='speeduck')
    parser.add_argument('--hz', type=float, default=1)
    parser.add_argument('--count', type=int, default=0, help='Frames to send, 0 runs until interrupted')
    parser.add_argument('--log', type=Path, help='Upload a closed candump or CSV file')
    parser.add_argument('--log-start-ms', type=int)
    parser.add_argument('--log-seconds', type=int, default=0)
    args = parser.parse_args()
    token = os.environ.get('SPEEDUCK_UPLOAD_TOKEN', '')
    if len(token) < 16 or not (0 < args.hz <= 20) or args.count < 0:
        parser.error('set SPEEDUCK_UPLOAD_TOKEN (16+ chars), use 0 < hz <= 20 and count >= 0')
    url = args.url.rstrip('/')
    endpoint = urlsplit(url)
    if endpoint.scheme not in ('http', 'https') or not endpoint.netloc or endpoint.path or endpoint.query or endpoint.fragment:
        parser.error('use an HTTP(S) base URL without a path')
    try:
        if args.log:
            if not 0 < args.log.stat().st_size <= 32 * 1024 * 1024:
                parser.error('log size must be between 1 byte and 32 MiB')
            data = args.log.read_bytes()
            query = {'name': args.log.name, 'sha256': hashlib.sha256(data).hexdigest(), 'seconds': args.log_seconds}
            if args.log_start_ms is not None:
                query['start_ms'] = args.log_start_ms
            status, reply = post(url + '/api/logs?' + urlencode(query), token, data, 'application/octet-stream')
            print(f'HTTP {status} log: {reply["url"]}', flush=True)
            if args.count == 0:
                return 0
        session, seq, started = uuid4().hex, 0, time.monotonic()
        while not args.count or seq < args.count:
            tick = time.monotonic()
            frame = sample(args.vehicle_id, session, seq, tick - started)
            try:
                status, reply = post(url + '/api/telemetry', token, json.dumps(frame).encode(), 'application/json')
                result = 'accepted' if reply['accepted'] else 'already received'
                print(f'HTTP {status} seq={seq} {result}', flush=True)
            except HTTPError as exc:
                if exc.code < 500 or args.count:
                    raise
                print(f'HTTP {exc.code}; retrying with a fresh reading', file=sys.stderr, flush=True)
            except (URLError, TimeoutError) as exc:
                if args.count:
                    raise
                print(f'{exc}; retrying with a fresh reading', file=sys.stderr, flush=True)
            seq += 1
            time.sleep(max(0, 1 / args.hz - (time.monotonic() - tick)))
    except KeyboardInterrupt:
        return 0
    except (HTTPError, URLError, OSError) as exc:
        print(exc, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
