// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

// Test support: a fetch that answers as the daemon does, and can be told not to.

import { vi } from 'vitest';

import { statusFor } from '../mock/server.mjs';
import type { Session } from '../src/api/types';

export const json = (body: unknown, status = 200): Response =>
  new Response(JSON.stringify(body), { status, headers: { 'Content-Type': 'application/json' } });

export const apiError = (status: number, code: string, message: string): Response =>
  json({ error: { code, message } }, status);

export type Handler = (path: string) => Response | Promise<Response>;

/**
 * Replaces fetch with `handler`, which is given the path after "api/v1/". Honours
 * the AbortSignal as a real fetch does, so cancelling a request in flight is
 * visible. Returns the mock, to count and inspect the calls.
 */
export function stubApi(handler: Handler) {
  const fetchMock = vi.fn((input: unknown, init?: RequestInit) => {
    const path = String(input).replace(/^api\/v1\//, '');
    return new Promise<Response>((resolve, reject) => {
      const signal = init?.signal;
      if (signal?.aborted === true) {
        reject(new DOMException('aborted', 'AbortError'));
        return;
      }
      signal?.addEventListener('abort', () => reject(new DOMException('aborted', 'AbortError')));
      Promise.resolve(handler(path)).then(resolve, reject);
    });
  });
  vi.stubGlobal('fetch', fetchMock);
  return fetchMock;
}

/** A request that never ends until it is aborted. */
export const hang = (): Promise<Response> => new Promise<Response>(() => {});

/** What a daemon without a login says of who is asking: the operator role, for everyone. */
export const NO_LOGIN: Session = { auth: 'none', idle_timeout_s: 0, role: 'operator', user: '' };

/** The session of a login as `user`, with `role`. */
export const SIGNED_IN = (user = 'ana', role: 'viewer' | 'operator' = 'operator'): Session => ({
  auth: 'password',
  idle_timeout_s: 900,
  role,
  user,
});

/**
 * A daemon that answers the questions of the page (who is asking, the status, the versions), and
 * 404 to the rest. `overrides` answers first, by path.
 */
export function answer(overrides: Record<string, Handler> = {}, session: unknown = NO_LOGIN): Handler {
  return (path) => {
    const own = overrides[path];
    if (own !== undefined) {
      return own(path);
    }
    switch (path) {
      case 'auth/session':
        return json(session);
      case 'status':
        return json(statusFor('ok', 10_000));
      case 'version':
        return json({ api: 'v1', bridge: { major: 1, minor: 0 }, version: '1.2.3' });
      case 'health':
        return json({ status: 'ok' });
      default:
        return apiError(404, 'not_found', 'no such resource');
    }
  };
}
