/**
 * Speeduck 遥测中转（Cloudflare Workers + Durable Object）
 *
 *   车（树莓派）──WebSocket /ws/car──┐
 *                                     ├─ CarRelay（只有一个实例）── 广播给所有网页 /ws/view
 *   日志上传 PUT /api/logs/<文件名> ──┘     └─ 保存最近的历史、日志文件
 *
 * 路由
 *   GET  /                    遥测网页（public/ 里的静态文件）
 *   WS   /ws/car?token=       车端上推；token 要等于 CAR_TOKEN
 *   WS   /ws/view?key=        网页订阅；key 等于 CONTROL_KEY 时才能改回报率
 *   GET  /api/status          车是否在线、最后一帧时间、在看人数
 *   GET  /api/logs            日志列表
 *   GET  /api/logs/<name>     下载日志（.log.gz）
 *   PUT  /api/logs/<name>     车端上传日志（Authorization: Bearer CAR_TOKEN）
 *
 * 日志默认存在 Durable Object 自带的 SQLite 里（免费计划可用，按 1 MB 分块）；
 * 如果在 wrangler.jsonc 里绑定了 R2（binding 名 LOGS），就改存 R2。
 */
import { DurableObject } from "cloudflare:workers";

const json = (obj, status = 200) =>
  new Response(JSON.stringify(obj), { status, headers: { "content-type": "application/json; charset=utf-8", "cache-control": "no-store" } });
const CHUNK = 1 << 20;
const HIST_EVERY_MS = 2000;      // 历史每 2 秒存一个点（不含电芯数组），控制写入次数
const HELLO_HIST_MIN = 30;       // 网页刚打开时补发最近 30 分钟
const PING_EVERY_MS = 2000;

export default {
  async fetch(req, env) {
    const { pathname } = new URL(req.url);
    if (pathname.startsWith("/ws/") || pathname.startsWith("/api/")) {
      return env.RELAY.get(env.RELAY.idFromName("car")).fetch(req);
    }
    return env.ASSETS.fetch(req);
  },
};

export class CarRelay extends DurableObject {
  constructor(ctx, env) {
    super(ctx, env);
    this.sql = ctx.storage.sql;
    this.sql.exec(`
      CREATE TABLE IF NOT EXISTS hist (ts INTEGER PRIMARY KEY, j TEXT);
      CREATE TABLE IF NOT EXISTS kv (k TEXT PRIMARY KEY, v TEXT);
      CREATE TABLE IF NOT EXISTS logs (name TEXT PRIMARY KEY, size INTEGER, start INTEGER, seconds INTEGER, frames INTEGER, uploaded INTEGER, chunks INTEGER);
      CREATE TABLE IF NOT EXISTS chunks (name TEXT, idx INTEGER, data BLOB, PRIMARY KEY (name, idx));`);
    this.last = null;          // 最近一帧（含电芯数组）
    this.carRtt = null;
    this.pings = new Map();
    this.pingId = 0;
    this.lastPing = 0;
    this.lastHist = 0;
    this.lastKv = 0;
    this.lastPrune = 0;
  }

  // ───────── 工具 ─────────
  views() { return this.ctx.getWebSockets("view"); }
  car(except) { return this.ctx.getWebSockets("car").find(w => w !== except && w.readyState === 1) || null; }
  broadcast(msg) {
    const s = typeof msg === "string" ? msg : JSON.stringify(msg);
    for (const ws of this.views()) { try { ws.send(s); } catch { /* 网页已关 */ } }
  }
  lastFrame() {
    if (this.last) return this.last;
    const row = this.sql.exec("SELECT v FROM kv WHERE k='last'").toArray()[0];
    return (this.last = row ? JSON.parse(row.v) : null);
  }

  // ───────── HTTP / WebSocket 入口 ─────────
  async fetch(req) {
    const url = new URL(req.url);
    const p = url.pathname;
    const upgrade = req.headers.get("Upgrade") === "websocket";

    if (p === "/ws/car") {
      if (!upgrade) return json({ error: "需要 WebSocket" }, 426);
      if (!this.env.CAR_TOKEN || url.searchParams.get("token") !== this.env.CAR_TOKEN) return json({ error: "token 不对" }, 401);
      for (const old of this.ctx.getWebSockets("car")) { try { old.close(4000, "replaced"); } catch { /* */ } }
      const [client, server] = Object.values(new WebSocketPair());
      this.ctx.acceptWebSocket(server, ["car"]);
      this.broadcast({ t: "car", online: true });
      return new Response(null, { status: 101, webSocket: client });
    }

    if (p === "/ws/view") {
      if (!upgrade) return json({ error: "需要 WebSocket" }, 426);
      const key = url.searchParams.get("key");
      const ctl = !!(this.env.CONTROL_KEY && key && key === this.env.CONTROL_KEY);
      const [client, server] = Object.values(new WebSocketPair());
      this.ctx.acceptWebSocket(server, ctl ? ["view", "ctl"] : ["view"]);
      const since = Date.now() - HELLO_HIST_MIN * 60000;
      const hist = this.sql.exec("SELECT j FROM hist WHERE ts >= ? ORDER BY ts", since).toArray().map(r => JSON.parse(r.j));
      server.send(JSON.stringify({ t: "hello", srv_ts: Date.now(), car_online: !!this.car(), ctl, last: this.lastFrame(), hist }));
      return new Response(null, { status: 101, webSocket: client });
    }

    if (p === "/api/status") {
      const last = this.lastFrame();
      return json({ car_online: !!this.car(), last_host_ts: last?.host_ts ?? null, last_srv_ts: last?.srv_ts ?? null, viewers: this.views().length, car_rtt: this.carRtt });
    }

    if (p === "/api/logs" && req.method === "GET") {
      const rows = this.sql.exec("SELECT name, size, start, seconds, frames, uploaded FROM logs ORDER BY start DESC, name DESC").toArray();
      return json(rows.map(r => ({ ...r, url: `/api/logs/${encodeURIComponent(r.name)}` })));
    }

    const m = p.match(/^\/api\/logs\/([^/]+)$/);
    if (m) {
      const name = decodeURIComponent(m[1]);
      if (!/^[\w.-]{1,120}$/.test(name)) return json({ error: "文件名不合法" }, 400);
      if (req.method === "PUT") return this.putLog(req, url, name);
      if (req.method === "GET") return this.getLog(name);
    }
    return json({ error: "没有这个地址" }, 404);
  }

  // ───────── WebSocket 消息 ─────────
  async webSocketMessage(ws, raw) {
    let m;
    try { m = JSON.parse(typeof raw === "string" ? raw : new TextDecoder().decode(raw)); } catch { return; }
    const tags = this.ctx.getTags(ws);
    const now = Date.now();

    if (tags.includes("car")) {
      if (m.t === "f" && m.d) {
        const d = m.d;
        d.srv_ts = now;
        d.car_rtt = this.carRtt;
        const prev = this.last;
        this.last = { ...d, cell_v: d.cell_v ?? prev?.cell_v ?? [], cell_t: d.cell_t ?? prev?.cell_t ?? [] };
        this.broadcast({ t: "f", d });
        if (now - this.lastHist >= HIST_EVERY_MS) {
          this.lastHist = now;
          const { cell_v, cell_t, log, ...slim } = d;
          this.sql.exec("INSERT OR REPLACE INTO hist (ts, j) VALUES (?, ?)", now, JSON.stringify(slim));
        }
        if (now - this.lastKv >= 10000) {
          this.lastKv = now;
          this.sql.exec("INSERT OR REPLACE INTO kv (k, v) VALUES ('last', ?)", JSON.stringify(this.last));
        }
        if (now - this.lastPrune >= 600000) {
          this.lastPrune = now;
          const hours = Number(this.env.HIST_HOURS || 24);
          this.sql.exec("DELETE FROM hist WHERE ts < ?", now - hours * 3600000);
        }
        if (now - this.lastPing >= PING_EVERY_MS) {
          this.lastPing = now;
          const id = ++this.pingId;
          this.pings.set(id, now);
          if (this.pings.size > 20) this.pings.delete(this.pings.keys().next().value);
          ws.send(JSON.stringify({ t: "ping", id }));
        }
      } else if (m.t === "pong" && this.pings.has(m.id)) {
        const rtt = now - this.pings.get(m.id);
        this.pings.delete(m.id);
        this.carRtt = this.carRtt == null ? rtt : Math.round(this.carRtt * 0.7 + rtt * 0.3);
      } else if (m.t === "ack") {
        this.broadcast({ t: "ack", id: m.id, ok: m.ok, report_hz: m.report_hz });
      } else if (m.t === "hello") {
        this.broadcast({ t: "car", online: true, report_hz: m.report_hz, version: m.version });
      }
      return;
    }

    // 网页
    if (m.t === "ping") {
      ws.send(JSON.stringify({ t: "pong", id: m.id, srv_ts: now }));
    } else if (m.t === "cmd") {
      if (!tags.includes("ctl")) return ws.send(JSON.stringify({ t: "err", id: m.id, msg: "需要控制密钥才能修改车辆设置" }));
      const car = this.car();
      if (!car) return ws.send(JSON.stringify({ t: "err", id: m.id, msg: "车辆不在线" }));
      car.send(JSON.stringify({ t: "cmd", id: m.id, cmd: m.cmd }));
    }
  }

  async webSocketClose(ws, code) {
    const isCar = this.ctx.getTags(ws).includes("car");
    try { ws.close(code === 1005 ? 1000 : code, "bye"); } catch { /* 已关 */ }
    if (isCar && !this.car(ws)) this.broadcast({ t: "car", online: false, srv_ts: Date.now() });
  }
  async webSocketError(ws) { await this.webSocketClose(ws, 1011); }

  // ───────── 日志 ─────────
  async putLog(req, url, name) {
    if (!this.env.CAR_TOKEN || req.headers.get("Authorization") !== `Bearer ${this.env.CAR_TOKEN}`) return json({ error: "token 不对" }, 401);
    if (this.sql.exec("SELECT 1 FROM logs WHERE name = ?", name).toArray().length) return json({ error: "已存在" }, 409);
    const body = await req.arrayBuffer();
    const q = k => { const v = Number(url.searchParams.get(k)); return Number.isFinite(v) ? v : null; };
    let chunks = -1;
    if (this.env.LOGS) {
      await this.env.LOGS.put(name, body, { httpMetadata: { contentType: "application/gzip" } });
    } else {
      chunks = Math.ceil(body.byteLength / CHUNK);
      for (let i = 0; i < chunks; i++) {
        this.sql.exec("INSERT INTO chunks (name, idx, data) VALUES (?, ?, ?)", name, i, body.slice(i * CHUNK, (i + 1) * CHUNK));
      }
    }
    this.sql.exec("INSERT INTO logs (name, size, start, seconds, frames, uploaded, chunks) VALUES (?, ?, ?, ?, ?, ?, ?)",
      name, body.byteLength, q("start"), q("seconds"), q("frames"), Date.now(), chunks);
    await this.enforceQuota(name);
    this.broadcast({ t: "logs" });
    return json({ ok: true, size: body.byteLength });
  }

  async enforceQuota(keep) {
    const quota = Number(this.env.LOG_QUOTA_MB || 900) * 1e6;
    let total = this.sql.exec("SELECT COALESCE(SUM(size), 0) AS s FROM logs").one().s;
    const old = this.sql.exec("SELECT name, size, chunks FROM logs WHERE name != ? ORDER BY uploaded", keep).toArray();
    for (const r of old) {
      if (total <= quota) break;
      if (r.chunks === -1 && this.env.LOGS) await this.env.LOGS.delete(r.name);
      this.sql.exec("DELETE FROM chunks WHERE name = ?", r.name);
      this.sql.exec("DELETE FROM logs WHERE name = ?", r.name);
      total -= r.size;
    }
  }

  async getLog(name) {
    const row = this.sql.exec("SELECT size, chunks FROM logs WHERE name = ?", name).toArray()[0];
    if (!row) return json({ error: "没有这个日志" }, 404);
    const headers = { "content-type": "application/gzip", "content-disposition": `attachment; filename="${name}"`, "content-length": String(row.size), "cache-control": "private, max-age=86400" };
    if (row.chunks === -1) {
      const obj = this.env.LOGS && await this.env.LOGS.get(name);
      return obj ? new Response(obj.body, { headers }) : json({ error: "R2 里找不到" }, 404);
    }
    const sql = this.sql;
    let i = 0;
    const stream = new ReadableStream({
      pull(ctrl) {
        const r = sql.exec("SELECT data FROM chunks WHERE name = ? AND idx = ?", name, i++).toArray()[0];
        if (r) ctrl.enqueue(new Uint8Array(r.data)); else ctrl.close();
      },
    });
    return new Response(stream, { headers });
  }
}
