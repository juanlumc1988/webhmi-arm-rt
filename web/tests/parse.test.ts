// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

// @vitest-environment node
import { describe, expect, it } from 'vitest';

import { statusFor } from '../mock/server.mjs';
import { parseHealth, parseStatus, parseVersion } from '../src/api/parse';
import { ApiError } from '../src/api/types';
import { problems, schema } from './contract';

const clone = <T>(v: T): T => structuredClone(v);
const accepted = (parse: (v: unknown) => unknown, value: unknown): boolean => {
  try {
    parse(value);
    return true;
  } catch (error) {
    expect(error).toBeInstanceOf(ApiError);
    expect((error as ApiError).kind).toBe('unexpected');
    return false;
  }
};

const GOOD = {
  ok: statusFor('ok', 12_345),
  stale: statusFor('stale', 12_345),
  waiting: statusFor('waiting', 12_345),
  disconnected: statusFor('disconnected', 12_345),
};

describe('parseStatus', () => {
  it('takes what the daemon sends in each state, and gives it back as it is', () => {
    for (const value of Object.values(GOOD)) {
      expect(parseStatus(clone(value))).toEqual(value);
    }
  });

  it('refuses a field that is not in the contract, at every level', () => {
    for (const damage of [
      (s: any) => { s.extra = 1; },
      (s: any) => { s.rt.extra = 1; },
      (s: any) => { s.status.extra = 1; },
      (s: any) => { s.telemetry.extra = 1; },
    ]) {
      const s = clone(GOOD.ok);
      damage(s);
      expect(accepted(parseStatus, s)).toBe(false);
    }
  });

  it('names the field that is wrong', () => {
    const s: any = clone(GOOD.ok);
    s.status.cycle_count = '5';
    expect(() => parseStatus(s)).toThrow(/\$\.status\.cycle_count/);
    const t: any = clone(GOOD.ok);
    delete t.telemetry.capacity;
    expect(() => parseStatus(t)).toThrow(/\$\.telemetry\.capacity is missing/);
    const u: any = clone(GOOD.ok);
    u.rt.state = 'broken';
    expect(() => parseStatus(u)).toThrow(/\$\.rt\.state.*disconnected, waiting, ok, stale/);
  });

  it('refuses anything that is not an object where one is wanted', () => {
    for (const bad of [null, 5, 'status', [], [{}], true]) {
      expect(accepted(parseStatus, bad)).toBe(false);
    }
  });
});

// The front end's boundary and the contract it is for must say the same thing. The
// document is the authority, and Ajv reads the document itself, so on a table of
// documents good and bad the two have to agree on every one.
describe('parseStatus and the OpenAPI document agree', () => {
  const damages: [string, (s: any) => void][] = [
    ['nothing', () => {}],
    ['an extra key at the top', (s) => { s.extra = 1; }],
    ['an extra key in rt', (s) => { s.rt.extra = 1; }],
    ['an extra key in status', (s) => { s.status.extra = 1; }],
    ['an extra key in telemetry', (s) => { s.telemetry.extra = 1; }],
    ['rt missing', (s) => { delete s.rt; }],
    ['status missing', (s) => { delete s.status; }],
    ['telemetry missing', (s) => { delete s.telemetry; }],
    ['a counter missing', (s) => { delete s.status.cycle_count; }],
    ['a counter as text', (s) => { s.status.cycle_count = '12'; }],
    ['a counter as a fraction', (s) => { s.status.mode = 1.5; }],
    ['a counter negative', (s) => { s.status.commands_applied = -1; }],
    ['a counter null', (s) => { s.status.flags = null; }],
    ['a ring figure negative', (s) => { s.telemetry.queued = -3; }],
    ['a ring figure as text', (s) => { s.telemetry.capacity = '1024'; }],
    ['the age negative', (s) => { s.rt.age_ms = -0.5; }],
    ['the age as text', (s) => { s.rt.age_ms = '1'; }],
    ['the age missing', (s) => { delete s.rt.age_ms; }],
    ['a state that does not exist', (s) => { s.rt.state = 'broken'; }],
    ['a state with the wrong case', (s) => { s.rt.state = 'OK'; }],
    ['a state as a number', (s) => { s.rt.state = 1; }],
    ['status as an array', (s) => { s.status = []; }],
    ['telemetry as text', (s) => { s.telemetry = 'none'; }],
  ];

  for (const [scenario, good] of Object.entries(GOOD)) {
    for (const [what, damage] of damages) {
      // A damage to a part the scenario does not have is a damage to nothing.
      const s: any = clone(good);
      try {
        damage(s);
      } catch {
        continue;
      }
      it(`${scenario}: ${what}`, () => {
        const contract = problems(schema('Status'), s).length === 0;
        expect(accepted(parseStatus, s)).toBe(contract);
      });
    }
  }
});

describe('parseVersion and parseHealth', () => {
  const version = { api: 'v1', bridge: { major: 1, minor: 0 }, version: '0.0.0' };

  it('take what the daemon sends', () => {
    expect(parseVersion(clone(version))).toEqual(version);
    expect(parseHealth({ status: 'ok' })).toEqual({ status: 'ok' });
  });

  it('agree with the document on what is not', () => {
    const damages: [string, (v: any) => void][] = [
      ['an extra key', (v) => { v.extra = 1; }],
      ['a missing key', (v) => { delete v.version; }],
      ['another api', (v) => { v.api = 'v2'; }],
      ['a number as the version', (v) => { v.version = 1; }],
      ['a bridge without its minor', (v) => { delete v.bridge.minor; }],
      ['a negative major', (v) => { v.bridge.major = -1; }],
      ['a fractional minor', (v) => { v.bridge.minor = 0.5; }],
    ];
    for (const [what, damage] of damages) {
      const v = clone(version);
      damage(v);
      expect(accepted(parseVersion, v), what).toBe(problems(schema('Version'), v).length === 0);
      expect(accepted(parseVersion, v), what).toBe(false);
    }
    for (const bad of [{ status: 'down' }, {}, { status: 'ok', extra: 1 }, 'ok', null]) {
      expect(accepted(parseHealth, bad)).toBe(problems(schema('Health'), bad).length === 0);
      expect(accepted(parseHealth, bad)).toBe(false);
    }
  });
});
