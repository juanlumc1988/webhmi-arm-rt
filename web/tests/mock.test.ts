// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

// @vitest-environment node
import { afterEach, beforeEach, describe, expect, it } from 'vitest';

import { SCENARIOS, createMock, statusFor } from '../mock/server.mjs';
import type { Mock } from '../mock/server.mjs';
import { problems, schema, schemaNameOf, spec, unsupportedKeywords } from './contract';

let mock: Mock;
let base: string;
let clock = 1_000_000;

beforeEach(async () => {
  clock = 1_000_000;
  mock = createMock({ now: () => clock });
  base = `http://127.0.0.1:${await mock.listen(0)}`;
});
afterEach(async () => {
  await mock.close();
});

const get = (path: string, init?: RequestInit) => fetch(base + path, init);

async function scenarioIs(name: string): Promise<void> {
  const response = await fetch(`${base}/__mock/scenario`, {
    method: 'POST',
    body: JSON.stringify({ scenario: name }),
  });
  expect(response.status).toBe(200);
}

describe('the document the mock is held to', () => {
  it('uses only what these tests understand', () => {
    for (const [name, definition] of Object.entries(spec.components.schemas)) {
      expect(unsupportedKeywords(definition, name)).toEqual([]);
    }
  });

  it('describes the same paths the mock serves, no more and no fewer', () => {
    expect([...mock.paths].sort()).toEqual(Object.keys(spec.paths).sort());
  });
});

describe('every operation, in every scenario, answers as the document says', () => {
  for (const scenario of SCENARIOS) {
    for (const [path, item] of Object.entries(spec.paths)) {
      const operation = item['get'];
      if (operation === undefined || path === '/api/v1/auth/session') {
        continue; // the operations that are not a GET are below; the session is a case of its own
      }
      it(`GET ${path} (${scenario})`, async () => {
        await scenarioIs(scenario);
        const documented = operation!.responses['200'];
        const response = await get(path);

        expect(response.status).toBe(200);
        expect(response.headers.get('content-type')).toBe('application/json');
        expect(response.headers.get('cache-control')).toBe('no-store');
        const body: unknown = await response.json();
        const validate = schema(schemaNameOf(documented));
        expect(problems(validate, body)).toEqual([]);
      });
    }
  }
});

describe('the four states of the real-time side', () => {
  it('are the four of the document, and each scenario shows its own', async () => {
    const enumerated = (spec.components.schemas['RtState'] as { enum: string[] }).enum;
    const seen: string[] = [];
    for (const scenario of ['ok', 'stale', 'waiting', 'disconnected']) {
      await scenarioIs(scenario);
      const body = (await (await get('/api/v1/status')).json()) as { rt: { state: string } };
      expect(body.rt.state).toBe(scenario);
      seen.push(body.rt.state);
    }
    expect([...seen].sort()).toEqual([...enumerated].sort());
  });

  it('carry what the daemon carries: nothing when disconnected, only the ring when waiting', () => {
    expect(statusFor('disconnected', 0)).toEqual({
      rt: { age_ms: null, state: 'disconnected' },
      status: null,
      telemetry: null,
    });
    const waiting = statusFor('waiting', 0);
    expect(waiting.status).toBeNull();
    expect(waiting.telemetry).not.toBeNull();
    expect(waiting.rt.age_ms).toBeNull();
  });

  it('show a status that moves when it is current and one that is frozen when it is stale', () => {
    const early = statusFor('ok', 10_000).status?.['cycle_count'] ?? 0;
    const later = statusFor('ok', 11_000).status?.['cycle_count'] ?? 0;
    expect(later).toBeGreaterThan(early);
    const first = statusFor('stale', 20_000);
    const second = statusFor('stale', 30_000);
    expect(first.rt.age_ms ?? 0).toBeGreaterThanOrEqual(5000);
    expect(second.rt.age_ms ?? 0).toBeGreaterThan(first.rt.age_ms ?? 0);
    expect(second.status?.['cycle_count']).toBe(first.status?.['cycle_count']);
  });
});

describe('the cycle scenario', () => {
  it('shows each state in turn and starts over', async () => {
    await scenarioIs('cycle');
    const states: string[] = [];
    for (let slot = 0; slot < 5; slot += 1) {
      clock = 1_000_000 + slot * 5000 + 100;
      const body = (await (await get('/api/v1/status')).json()) as { rt: { state: string } };
      states.push(body.rt.state);
    }
    expect(states).toEqual(['ok', 'stale', 'waiting', 'disconnected', 'ok']);
  });
});

describe('what the daemon does with what is not a plain GET', () => {
  it('answers HEAD with the length and no body', async () => {
    const response = await get('/api/v1/health', { method: 'HEAD' });
    expect(response.status).toBe(200);
    expect(response.headers.get('content-length')).toBe('15');
    expect(await response.text()).toBe('');
  });

  it('answers a wrong method with the 405 of the document and an Allow header', async () => {
    const documented = spec.components.responses['MethodNotAllowed'];
    expect(documented).toBeDefined();
    // Without a login there are no login routes: they are the 404 of the paths that are not here.
    const served = Object.entries(spec.paths).filter(([path]) => !path.startsWith('/api/v1/auth/') || path.endsWith('/session'));
    for (const [path, item] of served) {
      const allowed = Object.keys(item).map((m) => m.toUpperCase());
      for (const method of ['GET', 'POST', 'PUT', 'DELETE', 'PATCH']) {
        if (allowed.includes(method)) {
          continue;
        }
        const response = await get(path, { method });
        expect(response.status, `${method} ${path}`).toBe(405);
        expect(response.headers.get('allow')).toBe(allowed.includes('GET') ? 'GET, HEAD' : allowed.join(', '));
        expect(problems(schema('Error'), await response.json())).toEqual([]);
      }
    }
  });

  it('answers an unknown path with the 404 of the document', async () => {
    for (const path of ['/', '/api', '/api/v1', '/api/v1/nothing', '/api/v1/status/', '/API/v1/status']) {
      const response = await get(path);
      expect(response.status).toBe(404);
      expect(problems(schema('Error'), await response.json())).toEqual([]);
    }
  });

  it('ignores a query, as the daemon does', async () => {
    expect((await get('/api/v1/health?x=1')).status).toBe(200);
  });

  it('writes the keys in alphabetical order, as the daemon does, so that the bytes are the same', async () => {
    const text = await (await get('/api/v1/status')).text();
    expect(text.indexOf('"rt"')).toBeLessThan(text.indexOf('"status"'));
    expect(text.indexOf('"status"')).toBeLessThan(text.indexOf('"telemetry"'));
    expect(await (await get('/api/v1/version')).text()).toBe(
      '{"api":"v1","bridge":{"major":1,"minor":0},"version":"0.0.0-mock"}',
    );
  });
});

describe('the control of the mock itself, which is not the API', () => {
  it('refuses a scenario that does not exist and a method that is not POST', async () => {
    const bad = await fetch(`${base}/__mock/scenario`, { method: 'POST', body: '{"scenario":"loud"}' });
    expect(bad.status).toBe(400);
    expect((await fetch(`${base}/__mock/scenario`, { method: 'POST', body: 'not json' })).status).toBe(400);
    expect((await get('/__mock/scenario')).status).toBe(405);
  });

  it('refuses to be built with a scenario that does not exist', () => {
    expect(() => createMock({ scenario: 'loud' })).toThrow(/unknown scenario/);
    expect(() => mock.setScenario('loud')).toThrow(/unknown scenario/);
  });
});

describe('without a login (auth none)', () => {
  it('says so, and is the role it was given for everyone', async () => {
    const body = (await (await get('/api/v1/auth/session')).json()) as Record<string, unknown>;
    expect(problems(schema('Session'), body)).toEqual([]);
    expect(body).toEqual({ auth: 'none', idle_timeout_s: 0, role: 'operator', user: '' });
    const viewer = createMock({ anonymousRole: 'viewer' });
    const other = await viewer.listen(0);
    const answer = (await (await fetch(`http://127.0.0.1:${other}/api/v1/auth/session`)).json()) as { role: string };
    expect(answer.role).toBe('viewer');
    await viewer.close();
  });

  it('has no login and no logout: the daemon does not either', async () => {
    expect((await get('/api/v1/auth/login', { method: 'POST' })).status).toBe(404);
    expect((await get('/api/v1/auth/logout', { method: 'POST' })).status).toBe(404);
  });
});

const JSON_HEADERS = { 'Content-Type': 'application/json' };

describe('the commands', () => {
  const send = (body: string, headers: Record<string, string> = JSON_HEADERS) =>
    get('/api/v1/commands', { method: 'POST', headers, body });
  const statusNow = async () => ((await (await get('/api/v1/status')).json()) as { status: Record<string, number> }).status;

  it('are queued as the document says, and the mode they set is the mode the status shows', async () => {
    const response = await send('{"type":"set_mode","argument":3}');
    expect(response.status).toBe(202);
    expect(response.headers.get('cache-control')).toBe('no-store');
    const body = (await response.json()) as { id: number };
    expect(problems(schema('CommandAccepted'), body)).toEqual([]);
    expect((await statusNow())['mode']).toBe(3);
    const second = (await (await send('{"type":"nop"}')).json()) as { id: number };
    expect(second.id).toBe(body.id + 1);
  });

  it('count as applied, and the counters can be reset', async () => {
    clock += 100_000; // the natural counters of the status have a few by now
    const before = (await statusNow())['commands_applied'] ?? 0;
    await send('{"type":"nop"}');
    expect((await statusNow())['commands_applied']).toBe(before + 1);
    await send('{"type":"reset_counters"}');
    expect((await statusNow())['commands_applied']).toBe(0);
  });

  it('are refused as the document says when they are not a command', async () => {
    const refused: Array<[string, number, string]> = [
      ['{"type":"set_mode","argument":4}', 400, 'invalid_command'],
      ['{"type":"set_mode","argument":-1}', 400, 'invalid_command'],
      ['{"type":"nop","argument":1}', 400, 'invalid_command'],
      ['{"type":"set_mode","argument":1.5}', 400, 'invalid_command'],
      ['{"type":"set_mode","argument":"1"}', 400, 'invalid_command'],
      ['{"type":"reboot"}', 400, 'invalid_command'],
      ['{"type":"nop","extra":1}', 400, 'invalid_command'],
      ['[]', 400, 'invalid_command'],
      ['not json', 400, 'invalid_command'],
      [`{"type":"nop","pad":"${'x'.repeat(300)}"}`, 413, 'payload_too_large'],
    ];
    for (const [body, status, code] of refused) {
      const response = await send(body);
      expect(response.status, body).toBe(status);
      const answer = (await response.json()) as { error: { code: string } };
      expect(problems(schema('Error'), answer)).toEqual([]);
      expect(answer.error.code, body).toBe(code);
    }
    expect((await send('{"type":"nop"}', { 'Content-Type': 'text/plain' })).status).toBe(415);
    expect((await statusNow())['mode']).toBe(1); // nothing of that changed it
  });

  it('are not queued for a real-time side that is not running, and the answer says when to try again', async () => {
    for (const scenario of ['stale', 'waiting', 'disconnected']) {
      await scenarioIs(scenario);
      const response = await send('{"type":"set_mode","argument":2}');
      expect(response.status, scenario).toBe(503);
      expect(response.headers.get('retry-after')).toBe('1');
      expect(((await response.json()) as { error: { code: string } }).error.code).toBe('rt_unavailable');
    }
    await scenarioIs('ok');
    expect((await statusNow())['mode']).toBe(1);
  });
});

describe('with a login (auth password)', () => {
  let secured: Mock;
  let origin: string;
  beforeEach(async () => {
    secured = createMock({ auth: 'password', now: () => clock });
    origin = `http://127.0.0.1:${await secured.listen(0)}`;
  });
  afterEach(async () => {
    await secured.close();
  });

  const call = (path: string, init: RequestInit = {}) => fetch(origin + path, init);
  const login = (user: string, password: string) =>
    call('/api/v1/auth/login', { method: 'POST', headers: JSON_HEADERS, body: JSON.stringify({ user, password }) });
  const cookieOf = (response: Response) => (response.headers.get('set-cookie') ?? '').split(';')[0] ?? '';
  const command = (cookie: string, body = '{"type":"nop"}') =>
    call('/api/v1/commands', { method: 'POST', headers: { ...JSON_HEADERS, Cookie: cookie }, body });

  it('lets in only the health check and the login, and answers the rest 401 as the document says', async () => {
    expect((await call('/api/v1/health')).status).toBe(200);
    for (const path of ['/api/v1/status', '/api/v1/version', '/api/v1/auth/session', '/api/v1/nothing']) {
      const response = await call(path);
      expect(response.status, path).toBe(401);
      expect(problems(schema('Error'), await response.json())).toEqual([]);
    }
    expect((await call('/api/v1/commands', { method: 'POST', headers: JSON_HEADERS, body: '{"type":"nop"}' })).status).toBe(401);
    expect((await call('/api/v1/auth/logout', { method: 'POST' })).status).toBe(401);
  });

  it('starts a session with the right password, and says who and what they may do', async () => {
    const wrong = await login('ana', 'nope');
    expect(wrong.status).toBe(401);
    expect(wrong.headers.get('set-cookie')).toBeNull();
    expect(((await wrong.json()) as { error: { code: string } }).error.code).toBe('invalid_credentials');
    expect((await login('nobody', 'ana-password')).status).toBe(401);
    expect((await call('/api/v1/auth/login', { method: 'POST', headers: JSON_HEADERS, body: '{"user":"ana"}' })).status).toBe(400);

    const ok = await login('ana', 'ana-password');
    expect(ok.status).toBe(200);
    expect(ok.headers.get('set-cookie')).toMatch(/^webhmi_session=[0-9a-f]+; HttpOnly; SameSite=Strict; Path=\/api$/);
    const body = (await ok.json()) as Record<string, unknown>;
    expect(problems(schema('Session'), body)).toEqual([]);
    expect(body).toEqual({ auth: 'password', idle_timeout_s: 900, role: 'operator', user: 'ana' });

    const who = await call('/api/v1/auth/session', { headers: { Cookie: cookieOf(ok) } });
    expect(who.status).toBe(200);
    expect(await who.json()).toEqual(body);
  });

  it('lets an operator send a command and refuses a viewer with a 403', async () => {
    const operator = cookieOf(await login('ana', 'ana-password'));
    const viewer = cookieOf(await login('bob', 'bob-password'));
    expect((await command(operator)).status).toBe(202);
    const refused = await command(viewer);
    expect(refused.status).toBe(403);
    expect(((await refused.json()) as { error: { code: string } }).error.code).toBe('forbidden');
    // A viewer reads.
    expect((await call('/api/v1/status', { headers: { Cookie: viewer } })).status).toBe(200);
  });

  it('ends the session with the logout, and the cookie that was is no use', async () => {
    const cookie = cookieOf(await login('ana', 'ana-password'));
    const out = await call('/api/v1/auth/logout', { method: 'POST', headers: { Cookie: cookie } });
    expect(out.status).toBe(200);
    expect(problems(schema('LoggedOut'), await out.json())).toEqual([]);
    expect(out.headers.get('set-cookie')).toMatch(/^webhmi_session=; Max-Age=0/);
    expect((await call('/api/v1/status', { headers: { Cookie: cookie } })).status).toBe(401);
    expect(secured.sessions).toBe(0);
  });

  it('ends a session that is not used for as long as the document says, and not one that is', async () => {
    const used = cookieOf(await login('ana', 'ana-password'));
    const idle = cookieOf(await login('bob', 'bob-password'));
    for (let minute = 0; minute < 20; minute += 1) {
      clock += 60_000;
      expect((await call('/api/v1/status', { headers: { Cookie: used } })).status).toBe(200);
    }
    expect((await call('/api/v1/status', { headers: { Cookie: idle } })).status).toBe(401);
    expect((await call('/api/v1/status', { headers: { Cookie: used } })).status).toBe(200);
  });
});

// The contract test has to be able to fail: a validator that accepted anything
// would make everything above pass for ever.
describe('negative controls', () => {
  const validStatus = () => structuredClone(statusFor('ok', 10_000));

  it('catches a field that is not in the document, at every level', () => {
    const validate = schema('Status');
    expect(problems(validate, validStatus())).toEqual([]);
    for (const damage of [
      (s: any) => { s.extra = 1; },
      (s: any) => { s.rt.extra = 1; },
      (s: any) => { s.status.extra = 1; },
      (s: any) => { s.telemetry.extra = 1; },
    ]) {
      const s = validStatus();
      damage(s);
      expect(problems(validate, s)).not.toEqual([]);
    }
  });

  it('catches a missing field, a wrong type, a negative age and a state that does not exist', () => {
    const validate = schema('Status');
    for (const damage of [
      (s: any) => { delete s.telemetry; },
      (s: any) => { delete s.status.cycle_count; },
      (s: any) => { s.status.cycle_count = '5'; },
      (s: any) => { s.status.mode = 1.5; },
      (s: any) => { s.rt.age_ms = -1; },
      (s: any) => { s.rt.state = 'broken'; },
    ]) {
      const s = validStatus();
      damage(s);
      expect(problems(validate, s)).not.toEqual([]);
    }
  });
});
