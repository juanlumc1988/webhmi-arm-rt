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
//
// Who is asking (docs/adr/0008): `--auth none` (the default) has no login and everyone is the
// anonymous role (`--role`, operator by default so that the controls can be looked at);
// `--auth password` asks for a login of one of two users, ana (operator, password "ana-password")
// and bob (viewer, "bob-password"), by the cookie `webhmi_session`, with the same status codes the
// daemon answers with. `POST /api/v1/commands` changes what /status says (mode, counters) while
// the scenario is `ok`, and is refused as the daemon refuses it when it is not.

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

export const SESSION_COOKIE = 'webhmi_session';
const SESSION_IDLE_S = 900;
const MAX_LOGIN_BODY = 1024;
const MAX_COMMAND_BODY = 256;
const MAX_MODE = 3;
const COMMAND_TYPES = ['nop', 'set_mode', 'reset_counters'];
const DEFAULT_USERS = {
  ana: { password: 'ana-password', role: 'operator' },
  bob: { password: 'bob-password', role: 'viewer' },
};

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
export function createMock({
  scenario = 'ok',
  now = Date.now,
  auth = 'none',
  anonymousRole = 'operator',
  users = DEFAULT_USERS,
} = {}) {
  if (!SCENARIOS.includes(scenario)) {
    throw new Error(`unknown scenario '${scenario}' (the scenarios are: ${SCENARIOS.join(', ')})`);
  }
  if (auth !== 'none' && auth !== 'password') {
    throw new Error(`unknown auth mode '${auth}' (none or password)`);
  }
  if (anonymousRole !== 'viewer' && anonymousRole !== 'operator') {
    throw new Error(`unknown role '${anonymousRole}' (viewer or operator)`);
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

  // What the commands have done to the status the real-time side publishes.
  let mode = 1;
  let applied = 0;
  let appliedBase = 0;
  let rejectedBase = 0;
  let lastCommandId = 0;
  const natural = () => statusFor(effective(), now() - started);
  const status = () => {
    const body = natural();
    if (body.status !== null) {
      body.status.mode = mode;
      body.status.commands_applied = Math.max(0, body.status.commands_applied - appliedBase) + applied;
      body.status.commands_rejected = Math.max(0, body.status.commands_rejected - rejectedBase);
    }
    return body;
  };

  // The sessions of mode `password`: token -> { user, role, last }.
  const sessions = new Map();
  const live = (token) => {
    const session = sessions.get(token);
    if (session === undefined) {
      return undefined;
    }
    if (now() - session.last >= SESSION_IDLE_S * 1000) {
      sessions.delete(token);
      return undefined;
    }
    session.last = now();
    return session;
  };
  const tokenOf = (req) => {
    for (const part of (req.headers.cookie ?? '').split(';')) {
      const [name, ...value] = part.trim().split('=');
      if (name === SESSION_COOKIE) {
        return value.join('=');
      }
    }
    return undefined;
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
  const refuse = (req, res, code, status, message, extra = {}) =>
    send(req, res, status, errorBody(code, message), { 'Cache-Control': 'no-store', ...extra });

  // The body of a request, up to `limit` bytes: `undefined` if there is more.
  const readBody = (req, limit) =>
    new Promise((resolve) => {
      let raw = '';
      let over = false;
      req.on('data', (chunk) => {
        raw += chunk;
        if (raw.length > limit) {
          over = true;
          req.pause();
          resolve(undefined);
        }
      });
      req.on('end', () => {
        if (!over) {
          resolve(raw);
        }
      });
    });

  const isJson = (req) => /^application\/json\s*(;|$)/i.test(req.headers['content-type'] ?? '');

  // What a command body is, as docs/api/openapi.json says (CommandRequest): [type, argument], or a message.
  const parseCommand = (raw) => {
    let body;
    try {
      body = JSON.parse(raw);
    } catch {
      return 'the body must be a JSON object: {"type": ..., "argument": ...}';
    }
    if (body === null || typeof body !== 'object' || Array.isArray(body)) {
      return 'the body must be a JSON object: {"type": ..., "argument": ...}';
    }
    for (const key of Object.keys(body)) {
      if (key !== 'type' && key !== 'argument') {
        return `unknown field '${key.slice(0, 32)}'`;
      }
    }
    if (!COMMAND_TYPES.includes(body.type)) {
      return "'type' is needed: nop, set_mode or reset_counters";
    }
    const argument = body.argument ?? 0;
    if (!Number.isInteger(argument)) {
      return "'argument' is a whole number";
    }
    if (body.type === 'set_mode' ? argument < 0 || argument > MAX_MODE : argument !== 0) {
      return 'not a command the RT side accepts: argument out of range';
    }
    return [body.type, argument];
  };

  const login = async (req, res) => {
    const raw = await readBody(req, MAX_LOGIN_BODY);
    if (raw === undefined) {
      refuse(req, res, 'payload_too_large', 413, 'the request body is too large');
      return;
    }
    let body;
    try {
      body = JSON.parse(raw);
    } catch {
      body = undefined;
    }
    const keys = body !== null && typeof body === 'object' ? Object.keys(body) : [];
    if (
      keys.length !== 2 ||
      typeof body.user !== 'string' ||
      typeof body.password !== 'string'
    ) {
      refuse(req, res, 'bad_request', 400, 'the body is {"user": "...", "password": "..."}');
      return;
    }
    const user = Object.hasOwn(users, body.user) ? users[body.user] : undefined;
    if (user === undefined || user.password !== body.password) {
      refuse(req, res, 'invalid_credentials', 401, 'the user or the password is wrong');
      return;
    }
    const token = crypto.randomBytes(24).toString('hex');
    sessions.set(token, { user: body.user, role: user.role, last: now() });
    send(
      req,
      res,
      200,
      { auth: 'password', idle_timeout_s: SESSION_IDLE_S, role: user.role, user: body.user },
      { 'Cache-Control': 'no-store', 'Set-Cookie': `${SESSION_COOKIE}=${token}; HttpOnly; SameSite=Strict; Path=/api` },
    );
  };

  const command = async (req, res, identity) => {
    if (identity.role !== 'operator') {
      refuse(req, res, 'forbidden', 403, 'this is not allowed');
      return;
    }
    if (!isJson(req)) {
      refuse(req, res, 'unsupported_media_type', 415, 'the body is not application/json');
      return;
    }
    const raw = await readBody(req, MAX_COMMAND_BODY);
    if (raw === undefined) {
      refuse(req, res, 'payload_too_large', 413, 'a command is a name and a number');
      return;
    }
    const parsed = parseCommand(raw);
    if (typeof parsed === 'string') {
      refuse(req, res, 'invalid_command', 400, parsed);
      return;
    }
    if (effective() !== 'ok') {
      refuse(req, res, 'rt_unavailable', 503, 'the real-time side is not running, or has not published lately: the command was not queued', { 'Retry-After': '1' });
      return;
    }
    const [type, argument] = parsed;
    lastCommandId += 1;
    if (type === 'set_mode') {
      mode = argument;
      applied += 1;
    } else if (type === 'reset_counters') {
      const now_ = natural();
      appliedBase = now_.status?.commands_applied ?? 0;
      rejectedBase = now_.status?.commands_rejected ?? 0;
      applied = 0;
    } else {
      applied += 1;
    }
    send(req, res, 202, { id: lastCommandId }, { 'Cache-Control': 'no-store' });
  };

  // path -> method -> handler(req, res, identity). A handler that is not async answers by returning
  // the body of a 200.
  const routes = {
    '/api/v1/health': { GET: () => ({ status: 'ok' }) },
    '/api/v1/version': { GET: () => VERSION },
    '/api/v1/status': { GET: () => status() },
    '/api/v1/auth/session': {
      GET: (_req, _res, who) => ({
        auth,
        idle_timeout_s: auth === 'none' ? 0 : SESSION_IDLE_S,
        role: who.role,
        user: who.user,
      }),
    },
    '/api/v1/auth/login': { POST: login },
    '/api/v1/auth/logout': {
      POST: (_req, _res, who) => {
        endSession(who.token);
        return { logged_out: true };
      },
    },
    '/api/v1/commands': { POST: command },
  };
  const PUBLIC = new Set(['GET /api/v1/health', 'POST /api/v1/auth/login']);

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

    // Who is asking, before anything else: in mode `password` the API is for those with a session,
    // whatever they ask for (what does not exist included), and a role says what they may do.
    const method = req.method === 'HEAD' ? 'GET' : req.method;
    let who = { user: '', role: anonymousRole, token: undefined };
    if (auth === 'password' && path.startsWith('/api') && !PUBLIC.has(`${method} ${path}`)) {
      const token = tokenOf(req);
      const session = token === undefined ? undefined : live(token);
      if (session === undefined) {
        refuse(req, res, 'unauthorized', 401, 'authentication is required');
        return;
      }
      who = { user: session.user, role: session.role, token };
      if (method !== 'GET' && path !== '/api/v1/auth/logout' && session.role !== 'operator') {
        refuse(req, res, 'forbidden', 403, 'this is not allowed');
        return;
      }
    }

    const methods = routes[path];
    if (methods === undefined || (auth === 'none' && path.startsWith('/api/v1/auth/') && path !== '/api/v1/auth/session')) {
      send(req, res, 404, errorBody('not_found', 'no such resource'));
      return;
    }
    const handler = methods[method];
    if (handler === undefined) {
      const allowed = Object.keys(methods);
      send(req, res, 405, errorBody('method_not_allowed', 'this resource does not support that method'), {
        Allow: allowed.includes('GET') ? 'GET, HEAD' : allowed.join(', '),
      });
      return;
    }
    if (method === 'POST' && path === '/api/v1/auth/logout') {
      const result = handler(req, res, who);
      send(req, res, 200, result, {
        'Cache-Control': 'no-store',
        'Set-Cookie': `${SESSION_COOKIE}=; Max-Age=0; HttpOnly; SameSite=Strict; Path=/api`,
      });
      return;
    }
    if (method === 'POST') {
      void handler(req, res, who);
      return;
    }
    send(req, res, 200, handler(req, res, who), { 'Cache-Control': 'no-store' });
  });

  // A frame to every client, once in each period, while the real-time side is running.
  const endSession = (token) => {
    sessions.delete(token);
    // A WebSocket belongs to its session and ends with it (docs/adr/0008): 1008, policy.
    for (const socket of sockets) {
      if (socket.sessionToken === token) {
        socket.end(wsClose(1008, 'the session has ended'));
        sockets.delete(socket);
      }
    }
  };
  const ticker = setInterval(() => {
    for (const socket of sockets) {
      if (socket.sessionToken !== undefined && live(socket.sessionToken) === undefined) {
        endSession(socket.sessionToken);
      }
    }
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
    const token = tokenOf(req);
    if (auth === 'password' && (token === undefined || live(token) === undefined)) {
      const text = canonical(errorBody('unauthorized', 'authentication is required'));
      socket.end(`HTTP/1.1 401 Unauthorized\r\nContent-Type: application/json\r\nContent-Length: ${Buffer.byteLength(text)}\r\nConnection: close\r\n\r\n${text}`);
      return;
    }
    const accept = crypto.createHash('sha1').update(key + WS_GUID).digest('base64');
    socket.write(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${accept}\r\n\r\n`);
    socket.sessionToken = auth === 'password' ? token : undefined;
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
          if (socket.sessionToken !== undefined && live(socket.sessionToken) === undefined) {
            endSession(socket.sessionToken);
            return;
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
    /** The sessions there are now (mode `password`). */
    get sessions() {
      return sessions.size;
    },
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
  const options = { port: 8081, host: '127.0.0.1', scenario: 'ok', auth: 'none', role: 'operator' };
  for (let i = 0; i < argv.length; i += 2) {
    const name = argv[i];
    const value = argv[i + 1];
    if (value === undefined || !['--port', '--host', '--scenario', '--auth', '--role'].includes(name ?? '')) {
      throw new Error(`bad or incomplete option '${name}'\nusage: node mock/server.mjs [--port N] [--host ADDR] [--scenario ${SCENARIOS.join('|')}] [--auth none|password] [--role viewer|operator]`);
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
    const mock = createMock({ scenario: options.scenario, auth: options.auth, anonymousRole: options.role });
    const port = await mock.listen(options.port, options.host);
    console.log(`mock of the webhmi API on http://${options.host}:${port} (scenario: ${options.scenario}, auth: ${options.auth})`);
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
