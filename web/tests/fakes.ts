// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

// Test support: a fetch that answers as the daemon does, and can be told not to.

import { vi } from 'vitest';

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
