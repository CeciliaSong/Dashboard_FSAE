#!/usr/bin/env python3
"""Single-vehicle HTTP receiver and dashboard for Speeduck telemetry."""

import argparse
import base64
from contextlib import closing, contextmanager
import hashlib
import hmac
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import sqlite3
import tempfile
import threading
import time
from urllib.parse import parse_qs, urlsplit


PAGE = Path(__file__).with_name('telemetry-v25.html')
MAX_FRAME = 64 * 1024
MAX_LOG = 32 * 1024 * 1024
ID = re.compile(r'[A-Za-z0-9_-]{1,64}')
LOG_NAME = re.compile(r'[A-Za-z0-9_.-]{1,100}\.(log|txt|csv|asc)(\.gz)?')
NUMBERS = ('speed_kmh', 'speed_rpm', 'torq', 'torque_request_permil', 'rx_rate',
           'pack_voltage', 'pack_current', 'average_battery_kw', 'power_sample_seconds',
           'soc', 'cell_v_min', 'bms_max_temp', 'bms_min_temp', 'mtr_temp', 'mcu_temp',
           'bms_state', 'alarm_level', 'bms_alarm_level')
FLAGS = ('hv_ready', 'bms_pos_rly', 'bms_neg_rly', 'bms_voltage_live')


def now_ms():
    return time.time_ns() // 1_000_000


def integer(value, low=0, high=2**53 - 1):
    return type(value) is int and low <= value <= high


def number(value):
    return type(value) in (int, float) and -1e9 <= value <= 1e9


def validate_frame(frame, vehicle):
    if not isinstance(frame, dict) or frame.get('vehicle_id') != vehicle:
        raise ValueError('invalid vehicle_id')
    session = frame.get('session_id')
    if not isinstance(session, str) or not ID.fullmatch(session) or not integer(frame.get('seq')):
        raise ValueError('invalid session_id or seq')
    if not integer(frame.get('host_ts'), 1, 253402300799999) or type(frame.get('data_alive')) is not bool:
        raise ValueError('host_ts must be Unix milliseconds and data_alive must be boolean')
    result = {k: frame[k] for k in ('vehicle_id', 'session_id', 'seq', 'host_ts', 'data_alive')}
    for key in NUMBERS:
        if key in frame:
            if frame[key] is not None and not number(frame[key]):
                raise ValueError(f'invalid {key}')
            result[key] = frame[key]
    for key in FLAGS:
        if key in frame:
            if frame[key] is not None and type(frame[key]) is not bool:
                raise ValueError(f'invalid {key}')
            result[key] = frame[key]
    for key in ('cell_v', 'cell_t'):
        values = frame.get(key, [])
        if not isinstance(values, list) or len(values) > 512 or not all(map(number, values)):
            raise ValueError(f'invalid {key}')
        result[key] = values
    for key in ('alarm_text', 'mcu_fault_text'):
        value = frame.get(key, '')
        if not isinstance(value, str) or len(value) > 256:
            raise ValueError(f'invalid {key}')
        result[key] = value
    return result


class Store:
    def __init__(self, directory):
        self.logs = directory / 'logs'
        self.logs.mkdir(parents=True, exist_ok=True)
        self.db_path = directory / 'telemetry.sqlite3'
        self.changed = threading.Condition()
        with self.connect() as db:
            db.executescript('''
                PRAGMA journal_mode=WAL;
                CREATE TABLE IF NOT EXISTS frames (
                    id INTEGER PRIMARY KEY, session TEXT NOT NULL, seq INTEGER NOT NULL,
                    received INTEGER NOT NULL, captured INTEGER NOT NULL,
                    payload TEXT NOT NULL, UNIQUE(session, seq)
                );
                CREATE INDEX IF NOT EXISTS frames_captured ON frames(captured DESC,id DESC);
                CREATE TABLE IF NOT EXISTS logs (
                    id TEXT PRIMARY KEY, name TEXT NOT NULL, size INTEGER NOT NULL,
                    start INTEGER NOT NULL, seconds INTEGER NOT NULL
                );
            ''')

    def connect(self):
        return closing_connection(self.db_path)

    def put_frame(self, frame):
        with self.connect() as db:
            cursor = db.execute('INSERT OR IGNORE INTO frames(session,seq,received,captured,payload) VALUES(?,?,?,?,?)',
                                (frame['session_id'], frame['seq'], now_ms(), frame['host_ts'],
                                 json.dumps(frame, ensure_ascii=False)))
            accepted = bool(cursor.rowcount)
        if accepted:
            with self.changed:
                self.changed.notify_all()
        return accepted

    def frame_after(self, cursor):
        with self.connect() as db:
            # Deliver only the newest reading to a browser that has fallen behind.
            latest = db.execute('SELECT id,received,payload FROM frames ORDER BY captured DESC,id DESC LIMIT 1').fetchone()
        return latest if latest and latest[0] > cursor else None

    def list_logs(self):
        with self.connect() as db:
            rows = db.execute('SELECT id,name,size,start,seconds FROM logs ORDER BY start DESC LIMIT 200').fetchall()
        return [{'name': name, 'start': start, 'seconds': seconds, 'mb': size / 1_000_000,
                 'url': f'/api/logs/{key}'} for key, name, size, start, seconds in rows]

    def find_log(self, key):
        with self.connect() as db:
            return db.execute('SELECT name,size FROM logs WHERE id=?', (key,)).fetchone()


@contextmanager
def closing_connection(path):
    with closing(sqlite3.connect(path, timeout=10)) as db, db:
        yield db


class Handler(BaseHTTPRequestHandler):
    server_version = 'SpeeduckTelemetry/1'

    def setup(self):
        super().setup()
        self.connection.settimeout(20)

    def send_bytes(self, status, data, content_type, **headers):
        self.send_response(status)
        self.send_header('Content-Type', content_type)
        self.send_header('Content-Length', str(len(data)))
        self.send_header('X-Content-Type-Options', 'nosniff')
        for key, value in headers.items():
            self.send_header(key, value)
        self.end_headers()
        self.wfile.write(data)

    def reply(self, status, payload, **headers):
        self.send_bytes(status, json.dumps(payload).encode(), 'application/json', **headers)

    def authorize(self, expected, viewer=False):
        if not expected or hmac.compare_digest(self.headers.get('Authorization', '').encode(), expected):
            return True
        headers = {'WWW-Authenticate': 'Basic realm="Speeduck telemetry"'} if viewer else {}
        self.reply(401, {'error': 'authentication required'}, **headers)
        return False

    def do_GET(self):
        path = urlsplit(self.path).path
        if path == '/healthz':
            self.reply(200, {'ok': True})
            return
        if not self.authorize(self.server.viewer_auth, viewer=True):
            return
        if path == '/':
            page = PAGE.read_bytes().replace(b'<head>', b'<head><meta name="speeduck-server" content="1">', 1)
            self.send_bytes(200, page, 'text/html; charset=utf-8', **{'Cache-Control': 'no-store'})
        elif path == '/api/live':
            self.stream_frames()
        elif path == '/api/logs':
            self.reply(200, self.server.store.list_logs(), **{'Cache-Control': 'no-store'})
        elif re.fullmatch(r'/api/logs/[0-9a-f]{64}', path):
            self.download_log(path.rsplit('/', 1)[1])
        else:
            self.reply(404, {'error': 'not found'})

    def stream_frames(self):
        self.send_response(200)
        self.send_header('Content-Type', 'text/event-stream')
        self.send_header('Cache-Control', 'no-cache, no-transform')
        self.send_header('X-Accel-Buffering', 'no')
        self.end_headers()
        previous = self.headers.get('Last-Event-ID', '')
        cursor = int(previous) if previous.isascii() and previous.isdecimal() and len(previous) < 17 else 0
        try:
            while True:
                row = self.server.store.frame_after(cursor)
                if row:
                    cursor, received, payload = row
                    data = json.dumps({'age_ms': max(0, now_ms() - received), 'frame': json.loads(payload)}, ensure_ascii=False)
                    self.wfile.write(f'id: {cursor}\nevent: telemetry\ndata: {data}\n\n'.encode())
                else:
                    self.wfile.write(b': keepalive\n\n')
                    with self.server.store.changed:
                        self.server.store.changed.wait(timeout=1)
        except OSError:
            return

    def download_log(self, key):
        entry = self.server.store.find_log(key)
        if not entry:
            self.reply(404, {'error': 'log not found'})
            return
        name, size = entry
        with (self.server.store.logs / key).open('rb') as source:
            self.send_response(200)
            self.send_header('Content-Type', 'application/octet-stream')
            self.send_header('Content-Disposition', f'attachment; filename="{name}"')
            self.send_header('Content-Length', str(size))
            self.send_header('X-Content-Type-Options', 'nosniff')
            self.end_headers()
            for chunk in iter(lambda: source.read(64 * 1024), b''):
                self.wfile.write(chunk)

    def do_POST(self):
        url = urlsplit(self.path)
        if url.path not in ('/api/telemetry', '/api/logs'):
            self.reply(404, {'error': 'not found'})
            return
        if not self.authorize(self.server.upload_auth):
            return
        try:
            length = int(self.headers.get('Content-Length', '-1'))
            if length <= 0:
                raise ValueError('positive Content-Length required')
            limit = MAX_FRAME if url.path == '/api/telemetry' else MAX_LOG
            if length > limit:
                self.reply(413, {'error': 'request too large'})
                return
            if url.path == '/api/telemetry':
                data = self.rfile.read(length)
                if len(data) != length:
                    raise ValueError('incomplete frame')
                frame = validate_frame(json.loads(data), self.server.vehicle)
                accepted = self.server.store.put_frame(frame)
                self.reply(201 if accepted else 200, {'accepted': accepted, 'seq': frame['seq']})
            else:
                self.upload_log(length, parse_qs(url.query))
        except (ValueError, UnicodeError) as exc:
            self.reply(400, {'error': str(exc)})
        except TimeoutError:
            self.reply(408, {'error': 'upload timed out'})

    def upload_log(self, length, query):
        name = query.get('name', [''])[0]
        expected = query.get('sha256', [''])[0]
        if not LOG_NAME.fullmatch(name) or not re.fullmatch(r'[0-9a-f]{64}', expected):
            raise ValueError('valid log filename and SHA-256 required')
        start = int(query.get('start_ms', [str(now_ms())])[0])
        seconds = int(query.get('seconds', ['0'])[0])
        if not integer(start, 1, 253402300799999) or not integer(seconds, 0, 86400 * 30):
            raise ValueError('invalid log start or duration')
        store = self.server.store
        digest = hashlib.sha256()
        with tempfile.NamedTemporaryFile(dir=store.logs, delete=False) as target:
            temp = Path(target.name)
            try:
                remaining = length
                while remaining:
                    chunk = self.rfile.read(min(remaining, 64 * 1024))
                    if not chunk:
                        raise ValueError('incomplete log')
                    remaining -= len(chunk)
                    digest.update(chunk)
                    target.write(chunk)
                if not hmac.compare_digest(digest.hexdigest(), expected):
                    raise ValueError('log checksum mismatch')
                target.close()
                with store.connect() as db:
                    cursor = db.execute('INSERT OR IGNORE INTO logs VALUES(?,?,?,?,?)',
                                        (expected, name, length, start, seconds))
                    if cursor.rowcount:
                        temp.replace(store.logs / expected)
                    created = bool(cursor.rowcount)
            finally:
                target.close()
                temp.unlink(missing_ok=True)
        self.reply(201 if created else 200, {'id': expected, 'url': f'/api/logs/{expected}'})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--bind', default='127.0.0.1')
    parser.add_argument('--port', type=int, default=8080)
    parser.add_argument('--data-dir', type=Path, default=Path('telemetry-data'))
    parser.add_argument('--vehicle-id', default='speeduck')
    args = parser.parse_args()
    token = os.environ.get('SPEEDUCK_UPLOAD_TOKEN', '')
    viewer = os.environ.get('SPEEDUCK_VIEW_PASSWORD', '')
    if len(token) < 16 or not ID.fullmatch(args.vehicle_id):
        parser.error('set SPEEDUCK_UPLOAD_TOKEN to at least 16 characters and use a valid vehicle ID')
    if args.bind != '127.0.0.1' and not viewer:
        parser.error('set SPEEDUCK_VIEW_PASSWORD when binding outside loopback')
    server = ThreadingHTTPServer((args.bind, args.port), Handler)
    server.store = Store(args.data_dir)
    server.vehicle = args.vehicle_id
    server.upload_auth = f'Bearer {token}'.encode()
    server.viewer_auth = b'Basic ' + base64.b64encode(f'viewer:{viewer}'.encode()) if viewer else b''
    print(f'Speeduck telemetry listening on http://{args.bind}:{server.server_port}', flush=True)
    with server:
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == '__main__':
    main()
