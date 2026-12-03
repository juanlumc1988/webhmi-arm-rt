// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { ApiError } from './types';
import type {
  CommandAccepted,
  HealthResponse,
  RtState,
  RtStatus,
  Session,
  StatusResponse,
  Telemetry,
  VersionResponse,
} from './types';

// The boundary. What the daemon sends is checked against what the contract says
// before any of it is used: an object with exactly the documented keys (the document
// closes every object), numbers that are whole and not negative where it says so, a
// state that exists. A response that is not that is an error that names the field,
// not a page full of NaN.

type Json = unknown;

const fail = (path: string, what: string): never => {
  throw new ApiError('unexpected', `the daemon sent something unexpected: ${path} ${what}`);
};

function object(value: Json, path: string, keys: readonly string[]): Record<string, Json> {
  if (value === null || typeof value !== 'object' || Array.isArray(value)) {
    return fail(path, 'is not an object');
  }
  const record = value as Record<string, Json>;
  for (const key of keys) {
    if (!(key in record)) {
      fail(`${path}.${key}`, 'is missing');
    }
  }
  for (const key of Object.keys(record)) {
    if (!keys.includes(key)) {
      fail(`${path}.${key}`, 'is not in the contract');
    }
  }
  return record;
}

function count(value: Json, path: string): number {
  if (typeof value !== 'number' || !Number.isInteger(value) || value < 0) {
    return fail(path, 'is not a whole number from 0');
  }
  return value;
}

function nullable<T>(value: Json, read: (v: Json) => T): T | null {
  return value === null ? null : read(value);
}

const STATES: readonly RtState[] = ['disconnected', 'waiting', 'ok', 'stale'];

function rtStatus(value: Json, path: string): RtStatus {
  const o = object(value, path, [
    'cycle_count', 'mode', 'flags', 'worst_lateness_ns', 'commands_applied', 'commands_rejected',
  ]);
  return {
    cycle_count: count(o['cycle_count'], `${path}.cycle_count`),
    mode: count(o['mode'], `${path}.mode`),
    flags: count(o['flags'], `${path}.flags`),
    worst_lateness_ns: count(o['worst_lateness_ns'], `${path}.worst_lateness_ns`),
    commands_applied: count(o['commands_applied'], `${path}.commands_applied`),
    commands_rejected: count(o['commands_rejected'], `${path}.commands_rejected`),
  };
}

function telemetry(value: Json, path: string): Telemetry {
  const o = object(value, path, ['queued', 'dropped', 'high_water', 'capacity']);
  return {
    queued: count(o['queued'], `${path}.queued`),
    dropped: count(o['dropped'], `${path}.dropped`),
    high_water: count(o['high_water'], `${path}.high_water`),
    capacity: count(o['capacity'], `${path}.capacity`),
  };
}

export function parseStatus(value: Json): StatusResponse {
  const top = object(value, '$', ['rt', 'status', 'telemetry']);
  const rt = object(top['rt'], '$.rt', ['state', 'age_ms']);
  const state = rt['state'];
  if (typeof state !== 'string' || !STATES.includes(state as RtState)) {
    fail('$.rt.state', `is not one of ${STATES.join(', ')}`);
  }
  const age = nullable(rt['age_ms'], (v) => {
    if (typeof v !== 'number' || !Number.isFinite(v) || v < 0) {
      return fail('$.rt.age_ms', 'is not a number from 0');
    }
    return v;
  });
  return {
    rt: { state: state as RtState, age_ms: age },
    status: nullable(top['status'], (v) => rtStatus(v, '$.status')),
    telemetry: nullable(top['telemetry'], (v) => telemetry(v, '$.telemetry')),
  };
}

export function parseVersion(value: Json): VersionResponse {
  const top = object(value, '$', ['version', 'api', 'bridge']);
  if (typeof top['version'] !== 'string') {
    fail('$.version', 'is not a string');
  }
  if (top['api'] !== 'v1') {
    fail('$.api', 'is not "v1"');
  }
  const bridge = object(top['bridge'], '$.bridge', ['major', 'minor']);
  return {
    version: top['version'] as string,
    api: 'v1',
    bridge: { major: count(bridge['major'], '$.bridge.major'), minor: count(bridge['minor'], '$.bridge.minor') },
  };
}

export function parseHealth(value: Json): HealthResponse {
  const top = object(value, '$', ['status']);
  if (top['status'] !== 'ok') {
    fail('$.status', 'is not "ok"');
  }
  return { status: 'ok' };
}

export function parseSession(value: Json): Session {
  const top = object(value, '$', ['user', 'role', 'auth', 'idle_timeout_s']);
  if (typeof top['user'] !== 'string') {
    fail('$.user', 'is not a string');
  }
  if (top['role'] !== 'viewer' && top['role'] !== 'operator') {
    fail('$.role', 'is not viewer or operator');
  }
  if (top['auth'] !== 'none' && top['auth'] !== 'password') {
    fail('$.auth', 'is not none or password');
  }
  return {
    user: top['user'] as string,
    role: top['role'] as Session['role'],
    auth: top['auth'] as Session['auth'],
    idle_timeout_s: count(top['idle_timeout_s'], '$.idle_timeout_s'),
  };
}

export function parseLoggedOut(value: Json): true {
  const top = object(value, '$', ['logged_out']);
  if (top['logged_out'] !== true) {
    fail('$.logged_out', 'is not true');
  }
  return true;
}

export function parseCommandAccepted(value: Json): CommandAccepted {
  const top = object(value, '$', ['id']);
  const id = count(top['id'], '$.id');
  if (id < 1 || id > 4294967295) {
    fail('$.id', 'is not an id from 1 to 2^32-1');
  }
  return { id };
}
