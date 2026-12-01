// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { parseHealth, parseStatus, parseVersion } from './parse';
import { ApiError } from './types';
import type { HealthResponse, StatusResponse, VersionResponse } from './types';

// Addresses are relative to the page ("api/v1/..."), not rooted: the files work
// wherever the daemon serves them from, and `npm run dev` proxies /api.
const API = 'api/v1';

/** How long to wait for the daemon before calling it unreachable. */
export const DEFAULT_TIMEOUT_MS = 4000;

interface Options {
  signal?: AbortSignal;
  timeoutMs?: number;
}

/**
 * One GET of a JSON resource, as the contract describes it. Every way it can go
 * wrong is an ApiError of a kind the interface can say something about.
 */
export async function getJson<T>(
  path: string,
  parse: (value: unknown) => T,
  { signal, timeoutMs = DEFAULT_TIMEOUT_MS }: Options = {},
): Promise<T> {
  const own = new AbortController();
  let timedOut = false;
  const timer = setTimeout(() => {
    timedOut = true;
    own.abort();
  }, timeoutMs);
  const onOuterAbort = () => own.abort();
  signal?.addEventListener('abort', onOuterAbort);
  if (signal?.aborted === true) {
    own.abort();
  }

  try {
    let response: Response;
    try {
      response = await fetch(`${API}/${path}`, {
        signal: own.signal,
        cache: 'no-store',
        headers: { Accept: 'application/json' },
      });
    } catch {
      if (timedOut) {
        throw new ApiError('timeout', 'the daemon did not answer in time');
      }
      if (own.signal.aborted) {
        throw new ApiError('aborted', 'the request was cancelled');
      }
      throw new ApiError('unreachable', 'the daemon did not answer');
    }

    if (!response.ok) {
      throw new ApiError('http', await errorMessage(response), response.status);
    }
    let body: unknown;
    try {
      body = await response.json();
    } catch {
      if (timedOut) {
        throw new ApiError('timeout', 'the daemon did not answer in time');
      }
      throw new ApiError('unexpected', 'the daemon sent something that is not JSON');
    }
    return parse(body);
  } finally {
    clearTimeout(timer);
    signal?.removeEventListener('abort', onOuterAbort);
  }
}

// The message of the one error shape of the API, if the daemon sent it.
async function errorMessage(response: Response): Promise<string> {
  try {
    const body = (await response.json()) as { error?: { message?: unknown } };
    if (typeof body.error?.message === 'string') {
      return `${response.status}: ${body.error.message}`;
    }
  } catch {
    // Not the shape of the API (a proxy's page, say): the status is all there is.
  }
  return `${response.status} ${response.statusText}`.trim();
}

export const getStatus = (options?: Options): Promise<StatusResponse> =>
  getJson('status', parseStatus, options);

export const getVersion = (options?: Options): Promise<VersionResponse> =>
  getJson('version', parseVersion, options);

export const getHealth = (options?: Options): Promise<HealthResponse> =>
  getJson('health', parseHealth, options);
