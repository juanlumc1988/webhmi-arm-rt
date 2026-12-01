// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';

import { getHealth, getJson, getStatus, getVersion } from '../src/api/client';
import { ApiError } from '../src/api/types';
import { statusFor } from '../mock/server.mjs';
import { apiError, hang, json, stubApi } from './fakes';

beforeEach(() => {
  vi.useFakeTimers();
});
afterEach(() => {
  vi.useRealTimers();
  vi.unstubAllGlobals();
});

const failureOf = async (promise: Promise<unknown>): Promise<ApiError> => {
  try {
    await promise;
  } catch (error) {
    expect(error).toBeInstanceOf(ApiError);
    return error as ApiError;
  }
  throw new Error('it did not fail');
};

describe('getJson', () => {
  it('asks for the resource below api/v1, without the cache, and parses what comes back', async () => {
    const fetchMock = stubApi(() => json(statusFor('ok', 1000)));
    expect(await getStatus()).toEqual(statusFor('ok', 1000));

    expect(fetchMock).toHaveBeenCalledTimes(1);
    const [address, init] = fetchMock.mock.calls[0] ?? [];
    expect(address).toBe('api/v1/status');
    expect(init).toMatchObject({ cache: 'no-store', headers: { Accept: 'application/json' } });
  });

  it('asks for the other two resources where they are', async () => {
    const fetchMock = stubApi((path) =>
      json(path === 'version' ? { api: 'v1', bridge: { major: 1, minor: 0 }, version: '1.2.3' } : { status: 'ok' }),
    );
    expect((await getVersion()).version).toBe('1.2.3');
    expect((await getHealth()).status).toBe('ok');
    expect(fetchMock.mock.calls.map((c) => c[0])).toEqual(['api/v1/version', 'api/v1/health']);
  });

  it('is "unreachable" when the daemon does not answer at all', async () => {
    stubApi(() => Promise.reject(new TypeError('network error')));
    const error = await failureOf(getStatus());
    expect(error.kind).toBe('unreachable');
  });

  it('carries the message of an error of the API, and the status', async () => {
    stubApi(() => apiError(500, 'internal_error', 'the request could not be processed'));
    const error = await failureOf(getStatus());
    expect(error.kind).toBe('http');
    expect(error.status).toBe(500);
    expect(error.message).toBe('500: the request could not be processed');
  });

  it('says what it can of an error that is not the API\'s (a proxy page)', async () => {
    stubApi(() => new Response('<html>bad gateway</html>', { status: 502, statusText: 'Bad Gateway' }));
    const error = await failureOf(getStatus());
    expect(error).toMatchObject({ kind: 'http', status: 502, message: '502 Bad Gateway' });
  });

  it('is "unexpected" when the answer is not JSON, or is not what the contract says', async () => {
    stubApi(() => new Response('hello', { status: 200 }));
    expect((await failureOf(getStatus())).kind).toBe('unexpected');

    stubApi(() => json({ rt: { state: 'ok', age_ms: 1 } }));
    const shape = await failureOf(getStatus());
    expect(shape.kind).toBe('unexpected');
    expect(shape.message).toMatch(/\$\.status is missing/);
  });

  it('gives up after the time it was given, and says so', async () => {
    stubApi(hang);
    const pending = failureOf(getJson('status', (v) => v, { timeoutMs: 500 }));
    await vi.advanceTimersByTimeAsync(499);
    expect(vi.getTimerCount()).toBe(1);
    await vi.advanceTimersByTimeAsync(1);
    expect((await pending).kind).toBe('timeout');
  });

  it('waits four seconds when it is not told otherwise', async () => {
    stubApi(hang);
    const pending = failureOf(getStatus());
    await vi.advanceTimersByTimeAsync(3999);
    expect(vi.getTimerCount()).toBe(1);
    await vi.advanceTimersByTimeAsync(1);
    expect((await pending).kind).toBe('timeout');
  });

  it('is "aborted" when the caller cancels, before or during the request', async () => {
    stubApi(hang);
    const caller = new AbortController();
    const during = failureOf(getStatus({ signal: caller.signal }));
    caller.abort();
    expect((await during).kind).toBe('aborted');

    const before = failureOf(getStatus({ signal: caller.signal }));
    expect((await before).kind).toBe('aborted');
  });

  it('leaves no timer behind, whichever way it ends', async () => {
    stubApi(() => json({ status: 'ok' }));
    await getHealth();
    expect(vi.getTimerCount()).toBe(0);

    stubApi(() => Promise.reject(new TypeError('x')));
    await failureOf(getHealth());
    expect(vi.getTimerCount()).toBe(0);

    stubApi(() => json({ status: 'nope' }));
    await failureOf(getHealth());
    expect(vi.getTimerCount()).toBe(0);
  });
});
