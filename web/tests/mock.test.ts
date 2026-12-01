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
      it(`GET ${path} (${scenario})`, async () => {
        await scenarioIs(scenario);
        const operation = item['get'];
        expect(operation).toBeDefined();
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
    for (const path of Object.keys(spec.paths)) {
      for (const method of ['POST', 'PUT', 'DELETE', 'PATCH']) {
        const response = await get(path, { method });
        expect(response.status).toBe(405);
        expect(response.headers.get('allow')).toBe('GET, HEAD');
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
