// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';

import { getSession, login, logout, sendCommand } from '../src/api/auth';
import { getStatus, onUnauthorized } from '../src/api/client';
import { parseCommandAccepted, parseLoggedOut, parseSession } from '../src/api/parse';
import { ApiError } from '../src/api/types';
import { NO_LOGIN, SIGNED_IN, apiError, json, stubApi } from './fakes';
import { problems, schema } from './contract';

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

describe('who is asking', () => {
  it('is the session the daemon describes', async () => {
    stubApi(() => json(SIGNED_IN('ana', 'operator')));
    expect(await getSession()).toEqual(SIGNED_IN('ana', 'operator'));
  });

  it('is nobody (null) when the daemon says 401, and says nothing else to the page', async () => {
    stubApi(() => apiError(401, 'unauthorized', 'authentication is required'));
    const heard = vi.fn();
    const off = onUnauthorized(heard);
    expect(await getSession()).toBeNull();
    expect(heard).not.toHaveBeenCalled(); // asking whether there is a session is not a session that ended
    off();
  });

  it('is an error, not "nobody", when the daemon does not answer or answers what it should not', async () => {
    stubApi(() => apiError(500, 'internal_error', 'the request could not be processed'));
    expect((await failureOf(getSession())).status).toBe(500);
    stubApi(() => json({ user: 'ana', role: 'root', auth: 'password', idle_timeout_s: 900 }));
    expect((await failureOf(getSession())).kind).toBe('unexpected');
  });

  it('takes the session of a login as the daemon documents it', () => {
    expect(problems(schema('Session'), SIGNED_IN())).toEqual([]);
    expect(problems(schema('Session'), NO_LOGIN)).toEqual([]);
    expect(parseSession(NO_LOGIN)).toEqual(NO_LOGIN);
  });

  it('refuses what is not a session', () => {
    const good = SIGNED_IN();
    for (const bad of [
      null, [], {}, { ...good, extra: 1 }, { ...good, role: 'admin' }, { ...good, auth: 'basic' },
      { ...good, user: 5 }, { ...good, idle_timeout_s: -1 }, { ...good, idle_timeout_s: 1.5 },
    ]) {
      expect(() => parseSession(bad), JSON.stringify(bad)).toThrow(ApiError);
    }
  });
});

describe('the login', () => {
  it('posts the user and the password as JSON, and has the session back', async () => {
    const fetchMock = stubApi(() => json(SIGNED_IN('bob', 'viewer')));
    expect(await login('bob', 'bob-password')).toEqual(SIGNED_IN('bob', 'viewer'));
    const [address, init] = fetchMock.mock.calls[0] ?? [];
    expect(address).toBe('api/v1/auth/login');
    expect(init).toMatchObject({ method: 'POST', headers: { 'Content-Type': 'application/json' } });
    expect(JSON.parse(String((init as RequestInit).body))).toEqual({ user: 'bob', password: 'bob-password' });
  });

  it('is a 401 error for a wrong password, which does not say the session ended', async () => {
    stubApi(() => apiError(401, 'invalid_credentials', 'the user or the password is wrong'));
    const heard = vi.fn();
    const off = onUnauthorized(heard);
    const error = await failureOf(login('ana', 'nope'));
    expect(error.status).toBe(401);
    expect(error.code).toBe('invalid_credentials');
    expect(heard).not.toHaveBeenCalled();
    off();
  });

  it('carries how long to wait when the daemon is refusing for a time', async () => {
    stubApi(() => new Response(JSON.stringify({ error: { code: 'too_many_attempts', message: 'slow down' } }), { status: 429, headers: { 'Retry-After': '8' } }));
    const error = await failureOf(login('ana', 'nope'));
    expect(error.status).toBe(429);
    expect(error.retryAfterS).toBe(8);
  });

  it('ends with the logout', async () => {
    const fetchMock = stubApi(() => json({ logged_out: true }));
    expect(await logout()).toBe(true);
    expect(fetchMock.mock.calls[0]?.[0]).toBe('api/v1/auth/logout');
    expect(() => parseLoggedOut({ logged_out: false })).toThrow(ApiError);
    expect(() => parseLoggedOut({})).toThrow(ApiError);
  });
});

describe('a session that ends', () => {
  it('is told to whoever listens when any request of the page is answered 401', async () => {
    stubApi(() => apiError(401, 'unauthorized', 'authentication is required'));
    const heard = vi.fn();
    const off = onUnauthorized(heard);
    expect((await failureOf(getStatus())).status).toBe(401);
    expect(heard).toHaveBeenCalledTimes(1);
    off();
    await failureOf(getStatus());
    expect(heard).toHaveBeenCalledTimes(1); // and not once the listener has gone
  });
});

describe('a command', () => {
  it('is posted as JSON, and what is queued has its id', async () => {
    const fetchMock = stubApi(() => json({ id: 7 }, 202));
    expect(await sendCommand({ type: 'set_mode', argument: 2 })).toEqual({ id: 7 });
    const [address, init] = fetchMock.mock.calls[0] ?? [];
    expect(address).toBe('api/v1/commands');
    expect((init as RequestInit).method).toBe('POST');
    expect(JSON.parse(String((init as RequestInit).body))).toEqual({ type: 'set_mode', argument: 2 });
  });

  it('is sent without an argument when it has none', async () => {
    const fetchMock = stubApi(() => json({ id: 1 }, 202));
    await sendCommand({ type: 'reset_counters' });
    expect(JSON.parse(String((fetchMock.mock.calls[0]?.[1] as RequestInit).body))).toEqual({ type: 'reset_counters' });
  });

  it('says why it was not queued: the code and the time to wait', async () => {
    stubApi(() => new Response(JSON.stringify({ error: { code: 'queue_full', message: 'try again' } }), { status: 503, headers: { 'Retry-After': '1' } }));
    const error = await failureOf(sendCommand({ type: 'nop' }));
    expect(error.status).toBe(503);
    expect(error.code).toBe('queue_full');
    expect(error.retryAfterS).toBe(1);
  });

  it('is a session that ended when the daemon says 401, and a role that is not enough when it says 403', async () => {
    stubApi(() => apiError(401, 'unauthorized', 'authentication is required'));
    const heard = vi.fn();
    const off = onUnauthorized(heard);
    await failureOf(sendCommand({ type: 'nop' }));
    expect(heard).toHaveBeenCalledTimes(1);
    stubApi(() => apiError(403, 'forbidden', 'this is not allowed'));
    expect((await failureOf(sendCommand({ type: 'nop' }))).status).toBe(403);
    expect(heard).toHaveBeenCalledTimes(1);
    off();
  });

  it('is answered with an id, and nothing else', () => {
    expect(problems(schema('CommandAccepted'), { id: 1 })).toEqual([]);
    expect(parseCommandAccepted({ id: 4294967295 })).toEqual({ id: 4294967295 });
    for (const bad of [null, {}, { id: 0 }, { id: -1 }, { id: 1.5 }, { id: '1' }, { id: 1, extra: 1 }, { id: 4294967296 }]) {
      expect(() => parseCommandAccepted(bad), JSON.stringify(bad)).toThrow(ApiError);
    }
  });
});
