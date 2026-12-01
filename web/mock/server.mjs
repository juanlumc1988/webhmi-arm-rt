// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The API of webhmid, faked, so that the front end can be developed and tested
// without the device or the real-time process: `npm run mock`, and `npm run dev`
// sends /api to it.
//
// It speaks the contract of docs/api/openapi.json and nothing else, and its tests
// hold it to that document (every response is validated against it), so what the
// front end is built against is what the daemon sends. The state of the real-time
// side is chosen, not simulated by chance: the four states of `rt.state` are the
// four scenarios, so every one of them can be looked at.
//
//   node mock/server.mjs [--port 8081] [--host 127.0.0.1] [--scenario ok]
//
// It also serves the telemetry WebSocket (docs/api/telemetry-websocket.md), at /api/v1/telemetry:
// frames at 10 Hz while the scenario is `ok`, and none in the others, as the daemon sends none
// when the real-time side produces nothing. It answers a ping with a pong, as the daemon does.
//
// Scenarios: ok, stale, waiting, disconnected, and cycle (each in turn, every few
// seconds, for a demonstration). A development convenience that is not part of the
// API changes the scenario while it runs:  POST /__mock/scenario  {"scenario":"stale"}

import crypto from 'node:crypto';
import http from 'node:http';
import { pathToFileURL } from 'node:url';

export const SCENARIOS = ['ok', 'stale', 'waiting', 'disconnected', 'cycle'];

const CYCLE_ORDER = ['ok', 'stale', 'waiting', 'disconnected'];
const CYCLE_SECONDS = 5;

// The bridge's own version, and the program's: what /version says.
const VERSION = { api: 'v1', bridge: { major: 1, minor: 0 }, version: '0.0.0-mock' };

// JSON with the keys in alphabetical order, as the daemon writes it, so that a
// response of the mock and a response of the daemon are the same bytes.
function canonical(value) {
  if (Array.isArray(value)) {
    return `[${value.map(canonical).join(',')}]`;
  }
  if (value !== null && typeof value === 'object') {
    const keys = Object.keys(value).sort();
    return `{${keys.map((k) => `${JSON.stringify(k)}:${canonical(value[k])}`).join(',')}}`;
  }
  return JSON.stringify(value);
}

function errorBody(code, message) {
  return { error: { code, message } };
}

// ---- the telemetry WebSocket: as much of RFC 6455 as a page needs, and no library

const WS_GUID = '258EAFA5-E914-47DA-95CA-C5AB0DC85B11';
export const TELEMETRY_PATH = '/api/v1/telemetry';
export const TELEMETRY_HZ = 10;
const SIGNALS = 4;

// One frame as a server writes it: not masked.
function wsFrame(opcode, payload) {
  const length = payload.length;
  let header;
  if (length < 126) {
    header = Buffer.from([0x80 | opcode, length]);
  } else if (length < 65536) {
    header = Buffer.from([0x80 | opcode, 126, length >> 8, length & 0xff]);
  } else {
    header = Buffer.alloc(10);
    header[0] = 0x80 | opcode;
    header[1] = 127;
    header.writeBigUInt64BE(BigInt(length), 2);
  }
  return Buffer.concat([header, payload]);
}

const wsText = (text) => wsFrame(0x1, Buffer.from(text, 'utf8'));

function wsClose(code, reason = '') {
  const body = Buffer.alloc(2 + Buffer.byteLength(reason));
  body.writeUInt16BE(code, 0);
  body.write(reason, 2);
  return wsFrame(0x8, body);
}

// The frames a client sends, taken out of what has arrived: [{ opcode, payload }], and the rest.
function wsParse(buffer) {
  const frames = [];
  let at = 0;
  for (;;) {
    if (buffer.length - at < 2) {
      break;
    }
    const masked = (buffer[at + 1] & 0x80) !== 0;
    let length = buffer[at + 1] & 0x7f;
    let head = 2;
    if (length === 126) {
      if (buffer.length - at < 4) break;
      length = buffer.readUInt16BE(at + 2);
      head = 4;
    } else if (length === 127) {
      if (buffer.length - at < 10) break;
      length = Number(buffer.readBigUInt64BE(at + 2));
      head = 10;
    }
    const mask = masked ? 4 : 0;
    if (buffer.length - at < head + mask + length) {
      break;
    }
    const payload = Buffer.from(buffer.subarray(at + head + mask, at + head + mask + length));
    if (masked) {
      for (let i = 0; i < payload.length; i++) {
        payload[i] ^= buffer[at + head + (i % 4)];
      }
    }
    frames.push({ opcode: buffer[at] & 0x0f, payload });
    at += head + mask + length;
  }
  return { frames, rest: buffer.subarray(at) };
}

/** The frame of the telemetry the real-time side would have produced, `n` ticks in. */
export function telemetryFrame(n, elapsedMs) {
  const ts = Math.floor(elapsedMs * 1e6);
  const cycles = Math.floor(elapsedMs);
  return {
    coalesced: 96,
    rt_dropped: 0,
    seq: n,
    signals: Array.from({ length: SIGNALS }, (_, id) => ({
      flags: 0,
      id,
      seq: cycles * SIGNALS + id,
      ts_ns: ts,
      value: cycles * 1000 + id + (id === 1 ? -(cycles % 500) : 0),
    })),
    ts_ns: ts,
    type: 'telemetry',
    v: 1,
  };
}

/**
 * The status the real-time side would have published, for `scenario` and a
 * moment `elapsedMs` after the mock started.
 */
export function statusFor(scenario, elapsedMs) {
  if (scenario === 'disconnected') {
    return { rt: { age_ms: null, state: 'disconnected' }, status: null, telemetry: null };
  }
  const telemetryBase = { capacity: 1024, dropped: 0, high_water: 0, queued: 0 };
  if (scenario === 'waiting') {
    return { rt: { age_ms: null, state: 'waiting' }, status: null, telemetry: telemetryBase };
  }
  const stale = scenario === 'stale';
  // A 1 kHz control loop: a cycle per millisecond since the mock started. A stale
  // status is the last one the real-time side published before it went quiet, so
  // it does not move, and it gets older.
  const cycles = stale ? 123456 : Math.floor(elapsedMs);
  return {
    rt: { age_ms: stale ? 5000 + elapsedMs : 0.2, state: stale ? 'stale' : 'ok' },
    status: {
      commands_applied: Math.floor(cycles / 10000),
      commands_rejected: Math.floor(cycles / 250000),
      cycle_count: cycles,
      flags: 0,
      mode: 1,
      worst_lateness_ns: 38000 + (Math.floor(cycles / 1000) % 7) * 1500,
    },
    telemetry: {
      capacity: 1024,
      dropped: Math.floor(cycles / 600000),
      high_water: 42,
      queued: cycles % 40,
    },
  };
}

/**
 * A mock of the API. `listen()` resolves with the port; `close()` stops it.
 * `now` is replaceable so that tests control time.
 */
export function createMock({ scenario = 'ok', now = Date.now } = {}) {
  if (!SCENARIOS.includes(scenario)) {
    throw new Error(`unknown scenario '${scenario}' (the scenarios are: ${SCENARIOS.join(', ')})`);
  }
  let current = scenario;
  const started = now();

  const effective = () => {
    if (current !== 'cycle') {
      return current;
    }
    const slot = Math.floor((now() - started) / (CYCLE_SECONDS * 1000));
    return CYCLE_ORDER[slot % CYCLE_ORDER.length];
  };

  const routes = {
    '/api/v1/health': () => ({ status: 'ok' }),
    '/api/v1/version': () => VERSION,
    '/api/v1/status': () => statusFor(effective(), now() - started),
  };

  const send = (req, res, status, body, extra = {}) => {
    const text = canonical(body);
    res.writeHead(status, {
      'Content-Type': 'application/json',
      'Content-Length': Buffer.byteLength(text),
      ...extra,
    });
    res.end(req.method === 'HEAD' ? undefined : text);
  };

  const sockets = new Set();
  let frameNumber = 0;

  const server = http.createServer((req, res) => {
    const path = (req.url ?? '/').split('?')[0];

    if (path === '/__mock/scenario') {
      if (req.method !== 'POST') {
        send(req, res, 405, errorBody('method_not_allowed', 'POST a scenario'), { Allow: 'POST' });
        return;
      }
      let raw = '';
      req.on('data', (chunk) => {
        raw += chunk;
        if (raw.length > 1024) {
          req.destroy();
        }
      });
      req.on('end', () => {
        try {
          const wanted = JSON.parse(raw).scenario;
          if (!SCENARIOS.includes(wanted)) {
            throw new Error('unknown scenario');
          }
          current = wanted;
          send(req, res, 200, { scenario: current });
        } catch {
          send(req, res, 400, errorBody('bad_request', `scenario is one of: ${SCENARIOS.join(', ')}`));
        }
      });
      return;
    }

    const handler = routes[path];
    if (handler === undefined) {
      send(req, res, 404, errorBody('not_found', 'no such resource'));
      return;
    }
    if (req.method !== 'GET' && req.method !== 'HEAD') {
      send(req, res, 405, errorBody('method_not_allowed', 'this resource does not support that method'), {
        Allow: 'GET, HEAD',
      });
      return;
    }
    send(req, res, 200, handler(), { 'Cache-Control': 'no-store' });
  });

  // A frame to every client, once in each period, while the real-time side is running.
  const ticker = setInterval(() => {
    if (sockets.size === 0 || effective() !== 'ok') {
      return;
    }
    const frame = wsText(canonical(telemetryFrame(++frameNumber, now() - started)));
    for (const socket of sockets) {
      socket.write(frame);
    }
  }, 1000 / TELEMETRY_HZ);
  ticker.unref();

  server.on('upgrade', (req, socket) => {
    const path = (req.url ?? '/').split('?')[0];
    const key = req.headers['sec-websocket-key'];
    if (path !== TELEMETRY_PATH || typeof key !== 'string' || req.headers.upgrade?.toLowerCase() !== 'websocket') {
      const text = canonical(errorBody('not_found', 'no such resource'));
      socket.end(`HTTP/1.1 404 Not Found\r\nContent-Type: application/json\r\nContent-Length: ${Buffer.byteLength(text)}\r\nConnection: close\r\n\r\n${text}`);
      return;
    }
    const accept = crypto.createHash('sha1').update(key + WS_GUID).digest('base64');
    socket.write(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${accept}\r\n\r\n`);
    sockets.add(socket);
    let pending = Buffer.alloc(0);
    socket.on('data', (chunk) => {
      const parsed = wsParse(Buffer.concat([pending, chunk]));
      pending = parsed.rest;
      for (const { opcode, payload } of parsed.frames) {
        if (opcode === 0x8) {
          socket.end(wsClose(1000));
        } else if (opcode === 0x9) {
          socket.write(wsFrame(0xa, payload));
        } else if (opcode === 0x1) {
          let message;
          try {
            message = JSON.parse(payload.toString('utf8'));
          } catch {
            message = undefined;
          }
          if (message?.v === 1 && message.type === 'ping') {
            const id = typeof message.id === 'string' || typeof message.id === 'number' ? message.id : undefined;
            socket.write(wsText(canonical({ ...(id === undefined ? {} : { id }), type: 'pong', v: 1 })));
          } else {
            socket.write(wsText(canonical({ code: 'bad_message', message: 'the mock takes pings', type: 'error', v: 1 })));
            socket.end(wsClose(1008));
          }
        }
      }
    });
    socket.on('close', () => sockets.delete(socket));
    socket.on('error', () => sockets.delete(socket));
  });

  return {
    /** The paths of the API this serves, to be compared with the document's. */
    paths: Object.keys(routes),
    /** Clients of the telemetry WebSocket, now. */
    get clients() {
      return sockets.size;
    },
    listen(port = 0, host = '127.0.0.1') {
      return new Promise((resolve, reject) => {
        server.once('error', reject);
        server.listen(port, host, () => {
          server.off('error', reject);
          resolve(server.address().port);
        });
      });
    },
    close() {
      return new Promise((resolve) => {
        clearInterval(ticker);
        for (const socket of sockets) {
          socket.destroy();
        }
        server.closeAllConnections();
        server.close(() => resolve(undefined));
      });
    },
    setScenario(name) {
      if (!SCENARIOS.includes(name)) {
        throw new Error(`unknown scenario '${name}'`);
      }
      current = name;
    },
  };
}

function parseArguments(argv) {
  const options = { port: 8081, host: '127.0.0.1', scenario: 'ok' };
  for (let i = 0; i < argv.length; i += 2) {
    const name = argv[i];
    const value = argv[i + 1];
    if (value === undefined || !['--port', '--host', '--scenario'].includes(name ?? '')) {
      throw new Error(`bad or incomplete option '${name}'\nusage: node mock/server.mjs [--port N] [--host ADDR] [--scenario ${SCENARIOS.join('|')}]`);
    }
    if (name === '--port') {
      if (!/^\d+$/.test(value) || Number(value) > 65535) {
        throw new Error(`bad port '${value}'`);
      }
      options.port = Number(value);
    } else {
      options[name.slice(2)] = value;
    }
  }
  return options;
}

if (import.meta.url === pathToFileURL(process.argv[1] ?? '').href) {
  try {
    const options = parseArguments(process.argv.slice(2));
    const mock = createMock({ scenario: options.scenario });
    const port = await mock.listen(options.port, options.host);
    console.log(`mock of the webhmi API on http://${options.host}:${port} (scenario: ${options.scenario})`);
    for (const signal of ['SIGINT', 'SIGTERM']) {
      process.on(signal, () => {
        void mock.close().then(() => process.exit(0));
      });
    }
  } catch (error) {
    console.error(`mock: ${error.message}`);
    process.exit(2);
  }
}
