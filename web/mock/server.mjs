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
// Scenarios: ok, stale, waiting, disconnected, and cycle (each in turn, every few
// seconds, for a demonstration). A development convenience that is not part of the
// API changes the scenario while it runs:  POST /__mock/scenario  {"scenario":"stale"}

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

  return {
    /** The paths of the API this serves, to be compared with the document's. */
    paths: Object.keys(routes),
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
