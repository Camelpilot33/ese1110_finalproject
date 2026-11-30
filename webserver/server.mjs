#!/usr/bin/env node
// Obsv webserver. No dependencies, Node 22+.
//
// Port 3000 (PORT):        admin page + its API, only from this computer;
//                          POST /api/report from sensors on the LAN (token required).
// Port 3001 (PUBLIC_PORT): read-only public page. Safe to put on the internet.
//
// Data lives in webserver/data/ (DATA_DIR): events.jsonl (every on/off edge),
// devices.json, bookings.json, rooms.json, token.
import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
import os from 'node:os';

const HERE = import.meta.dirname;
const DATA = process.env.DATA_DIR || path.join(HERE, 'data');
const PORT = Number(process.env.PORT || 3000);
const PUBLIC_PORT = Number(process.env.PUBLIC_PORT || 3001);
const MERGE_MS = 5 * 60_000; // ons this close merge into one occupied block; occupied lasts this long after motion
const OFFLINE_MS = 90_000;   // sensors send a heartbeat every 30 s
const SLOTS = 48;            // 30-minute booking slots per day
const ROOM_RE = /^[A-Za-z0-9-]{1,16}$/;

// ---------------------------------------------------------------- storage
fs.mkdirSync(DATA, { recursive: true });
const file = (n) => path.join(DATA, n);
const readJson = (n, fallback) => {
  try { return JSON.parse(fs.readFileSync(file(n), 'utf8')); } catch { return fallback; }
};
const writeJson = (n, v) => {
  fs.writeFileSync(file(n) + '.tmp', JSON.stringify(v, null, 1));
  fs.renameSync(file(n) + '.tmp', file(n));
};

let token = fs.existsSync(file('token')) ? fs.readFileSync(file('token'), 'utf8').trim() : '';
if (!token) {
  token = crypto.randomBytes(16).toString('hex');
  fs.writeFileSync(file('token'), token + '\n', { mode: 0o600 });
}

const events = []; // {t, room, device, m}: m=1 PIR went high, m=0 went low
if (fs.existsSync(file('events.jsonl'))) {
  for (const line of fs.readFileSync(file('events.jsonl'), 'utf8').split('\n')) {
    try { if (line) events.push(JSON.parse(line)); } catch { /* half-written last line */ }
  }
}
const devices = readJson('devices.json', {});   // id -> {room, m, lastSeen, rssi}
const bookings = readJson('bookings.json', {}); // room -> "YYYY-MM-DD" -> "0110..." (48 chars)
const rooms = new Set(readJson('rooms.json', []));
for (const e of events) rooms.add(e.room);
for (const r in bookings) rooms.add(r);

function addEvent(e) {
  events.push(e);
  fs.appendFileSync(file('events.jsonl'), JSON.stringify(e) + '\n');
}
function addRoom(r) {
  if (rooms.has(r)) return;
  rooms.add(r);
  writeJson('rooms.json', [...rooms]);
}

// Air reading from the optional ENS160 + AHT21: keep only well-formed fields.
const ENV_STATES = ['ok', 'warm-up', 'start-up', 'invalid'];
function parseEnv(b) {
  const num = (v, lo, hi) => (typeof v === 'number' && Number.isFinite(v) && v >= lo && v <= hi ? v : undefined);
  const env = {
    t: num(b.t, -40, 85), rh: num(b.rh, 0, 100),
    aqi: Number.isInteger(b.aqi) ? num(b.aqi, 1, 5) : undefined,
    tvoc: num(b.tvoc, 0, 65000), eco2: num(b.eco2, 0, 65000),
    state: ENV_STATES[b.envState],
  };
  for (const k in env) if (env[k] === undefined) delete env[k];
  return Object.keys(env).length ? env : null;
}

function report({ device, room, m, rssi, env }, now) {
  const d = devices[device] ?? (devices[device] = { m: 0 });
  // Back after being offline while on: count it as off from when we last heard it.
  if (d.m === 1 && d.lastSeen && now - d.lastSeen > OFFLINE_MS) {
    addEvent({ t: d.lastSeen, room: d.room, device, m: 0 });
    d.m = 0;
  }
  // Reflashed into another room while on: close the old room.
  if (d.m === 1 && d.room !== room) {
    addEvent({ t: now, room: d.room, device, m: 0 });
    d.m = 0;
  }
  if (d.m !== m) {
    addEvent({ t: now, room, device, m });
    console.log(`[${new Date(now).toLocaleTimeString()}] room ${room} (${device}) ${m ? 'ON' : 'off'}`);
  }
  if (!d.lastSeen || d.room !== room) console.log(`sensor ${device} reporting for room ${room}`);
  Object.assign(d, { room, m, lastSeen: now, rssi });
  if (env) d.env = { ...env, at: now };
  addRoom(room);
  writeJson('devices.json', devices);
}

// ---------------------------------------------------------------- intervals
function union(list) {
  list.sort((a, b) => a[0] - b[0]);
  const out = [];
  for (const [a, b] of list) {
    const last = out.at(-1);
    if (last && a <= last[1]) last[1] = Math.max(last[1], b);
    else out.push([a, b]);
  }
  return out;
}

// Raw: exactly when the PIR output was high, any sensor in the room.
function rawIntervals(room, now) {
  const open = {}, list = [];
  for (const e of events) {
    if (e.room !== room) continue;
    if (e.m === 1) open[e.device] ??= e.t;
    else if (open[e.device] != null) { list.push([open[e.device], e.t]); delete open[e.device]; }
  }
  for (const [id, start] of Object.entries(open)) {
    const d = devices[id];
    list.push([start, !d ? start : now - d.lastSeen > OFFLINE_MS ? d.lastSeen : now]);
  }
  return union(list);
}

// Occupied: raw ons less than 5 min apart merged into one block. The latest block
// runs on to now while its last motion is under 5 min old ("occupied now").
function occupiedIntervals(raw, now) {
  const out = [];
  for (const [a, b] of raw) {
    const last = out.at(-1);
    if (last && a - last[1] <= MERGE_MS) last[1] = Math.max(last[1], b);
    else out.push([a, b]);
  }
  const last = out.at(-1);
  const occupiedNow = !!last && now - last[1] <= MERGE_MS;
  if (occupiedNow) last[1] = now;
  return { occupied: out, occupiedNow };
}

// ---------------------------------------------------------------- days
const pad = (n) => String(n).padStart(2, '0');
const isDate = (s) => /^\d{4}-\d{2}-\d{2}$/.test(s ?? '');
const today = (now) => {
  const d = new Date(now);
  return `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())}`;
};
// SLOTS + 1 edges, local time: 00:00, 00:30, ... next 00:00
const slotEdges = (date) => {
  const [y, m, d] = date.split('-').map(Number);
  return Array.from({ length: SLOTS + 1 }, (_, i) => new Date(y, m - 1, d, 0, 30 * i).getTime());
};
const toSlots = (list, edges) => edges.slice(0, -1)
  .map((s, i) => (list.some(([a, b]) => a < edges[i + 1] && b > s) ? '1' : '0')).join('');
const byRoom = (a, b) => a.localeCompare(b, undefined, { numeric: true });

// One day's data. win = [from, to] narrows the raw/occupied intervals (admin "last hour").
function day(date, now, win) {
  const edges = slotEdges(date);
  const [from, to] = win ?? [edges[0], edges[SLOTS]];
  const clip = (list) => list.filter(([a, b]) => b >= from && a <= to)
    .map(([a, b]) => [Math.max(a, from), Math.min(b, to)]);
  const nowSlot = edges.findIndex((s, i) => i < SLOTS && now >= s && now < edges[i + 1]);
  return {
    date, now, from, to, nowSlot, publicPort: PUBLIC_PORT,
    rooms: [...rooms].sort(byRoom).map((room) => {
      const raw = rawIntervals(room, now);
      const { occupied, occupiedNow } = occupiedIntervals(raw, now);
      // Latest air reading from an online sensor in the room, if any.
      const env = Object.values(devices)
        .filter((d) => d.room === room && d.env && now - d.lastSeen <= OFFLINE_MS)
        .map((d) => d.env).sort((a, b) => b.at - a.at)[0] ?? null;
      return {
        room,
        booked: bookings[room]?.[date] ?? '0'.repeat(SLOTS),
        occupiedSlots: toSlots(occupied, edges),
        occupiedNow,
        env,
        raw: clip(raw),
        occupied: clip(occupied),
        devices: Object.entries(devices).filter(([, d]) => d.room === room).map(([id, d]) => ({
          id, m: d.m, lastSeen: d.lastSeen, rssi: d.rssi, online: now - d.lastSeen <= OFFLINE_MS,
        })),
      };
    }),
  };
}

// ---------------------------------------------------------------- http
function send(res, code, body, type = 'application/json') {
  res.writeHead(code, { 'content-type': type, 'cache-control': 'no-store' });
  res.end(typeof body === 'string' ? body : JSON.stringify(body));
}
async function readBody(req) {
  let s = '';
  for await (const chunk of req) {
    s += chunk;
    if (s.length > 10_000) throw new Error('body too large');
  }
  return JSON.parse(s || '{}');
}
const page = (name) => fs.readFileSync(path.join(HERE, name), 'utf8');
// "This computer": loopback, or any of its own addresses (opening http://<own IP>:3000 on it).
const isLocal = (req) => {
  const ip = req.socket.remoteAddress.replace(/^::ffff:/, '');
  return Object.values(os.networkInterfaces()).flat().some((i) => i.address === ip);
};
const html = 'text/html; charset=utf-8';

http.createServer(async (req, res) => {
  const url = new URL(req.url, 'http://x');
  const now = Date.now();
  try {
    if (req.method === 'POST' && url.pathname === '/api/report') {
      if (req.headers.authorization !== `Bearer ${token}`) return send(res, 401, { error: 'bad token' });
      const b = await readBody(req);
      if (!/^[0-9a-f]{6,12}$/.test(b.device) || !ROOM_RE.test(b.room) || ![0, 1].includes(b.m)) {
        return send(res, 400, { error: 'bad report' });
      }
      report({ device: b.device, room: b.room, m: b.m, rssi: Number(b.rssi) || null, env: parseEnv(b) }, now);
      return send(res, 200, { ok: true });
    }
    if (!isLocal(req)) {
      return send(res, 403, `The admin page only opens on the server computer. Public page: port ${PUBLIC_PORT}.\n`, 'text/plain');
    }
    if (req.method === 'GET' && url.pathname === '/') return send(res, 200, page('admin.html'), html);
    if (req.method === 'GET' && url.pathname === '/api/day') {
      const date = isDate(url.searchParams.get('date')) ? url.searchParams.get('date') : today(now);
      const from = Number(url.searchParams.get('from')), to = Number(url.searchParams.get('to'));
      return send(res, 200, day(date, now, from && to ? [from, to] : undefined));
    }
    if (req.method === 'PUT' && url.pathname === '/api/bookings') {
      const b = await readBody(req);
      if (!ROOM_RE.test(b.room) || !isDate(b.date) || !/^[01]{48}$/.test(b.slots)) {
        return send(res, 400, { error: 'need room, date, slots (48 x 0/1)' });
      }
      (bookings[b.room] ??= {})[b.date] = b.slots;
      addRoom(b.room);
      writeJson('bookings.json', bookings);
      return send(res, 200, { ok: true });
    }
    if (req.method === 'POST' && url.pathname === '/api/rooms') {
      const b = await readBody(req);
      if (!ROOM_RE.test(b.room)) return send(res, 400, { error: 'room: letters, digits, dashes' });
      addRoom(b.room);
      return send(res, 200, { ok: true });
    }
    send(res, 404, { error: 'not found' });
  } catch (e) {
    send(res, 400, { error: e.message });
  }
}).listen(PORT, () => console.log(`admin + sensor reports on port ${PORT}`));

http.createServer((req, res) => {
  const url = new URL(req.url, 'http://x');
  if (req.method !== 'GET') return send(res, 405, { error: 'read only' });
  if (url.pathname === '/') return send(res, 200, page('public.html'), html);
  if (url.pathname === '/api/public') {
    const now = Date.now();
    const date = isDate(url.searchParams.get('date')) ? url.searchParams.get('date') : today(now);
    const d = day(date, now);
    return send(res, 200, {
      date, today: today(now), now, nowSlot: d.nowSlot,
      rooms: d.rooms.map((r) => ({
        room: r.room, booked: r.booked, occupied: r.occupiedSlots, occupiedNow: r.occupiedNow,
        sensor: !r.devices.length ? 'none' : r.devices.some((x) => x.online) ? 'online' : 'offline',
        env: r.env,
      })),
    });
  }
  send(res, 404, { error: 'not found' });
}).listen(PUBLIC_PORT, () => console.log(`public page on port ${PUBLIC_PORT}`));
