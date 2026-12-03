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

interface RequestOptions extends Options {
  method?: 'GET' | 'POST';
  /** The body of a POST, which is sent as JSON. */
  body?: unknown;
  /** Whether a 401 says the session is over (it does, but not for the question of whether there is one). */
  announce401?: boolean;
}

// Who wants to know that the daemon says the session is over: one has to sign in again.
const unauthorizedListeners = new Set<() => void>();

export function onUnauthorized(listener: () => void): () => void {
  unauthorizedListeners.add(listener);
  return () => unauthorizedListeners.delete(listener);
}

/** The session is over (a 401 for a request that needed one, or a WebSocket closed for it). */
export function notifyUnauthorized(): void {
  for (const listener of [...unauthorizedListeners]) {
    listener();
  }
}

/**
 * One request for a JSON resource, as the contract describes it. Every way it can go
 * wrong is an ApiError of a kind the interface can say something about.
 */
export async function requestJson<T>(
  path: string,
  parse: (value: unknown) => T,
  { method = 'GET', body, announce401 = true, signal, timeoutMs = DEFAULT_TIMEOUT_MS }: RequestOptions = {},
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
        method,
        signal: own.signal,
        cache: 'no-store',
        headers: {
          Accept: 'application/json',
          ...(method === 'POST' ? { 'Content-Type': 'application/json' } : {}),
        },
        ...(body === undefined ? {} : { body: JSON.stringify(body) }),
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
      if (response.status === 401 && announce401) {
        notifyUnauthorized();
      }
      throw await errorOf(response);
    }
    let answer: unknown;
    try {
      answer = await response.json();
    } catch {
      if (timedOut) {
        throw new ApiError('timeout', 'the daemon did not answer in time');
      }
      throw new ApiError('unexpected', 'the daemon sent something that is not JSON');
    }
    return parse(answer);
  } finally {
    clearTimeout(timer);
    signal?.removeEventListener('abort', onOuterAbort);
  }
}

/** One GET of a JSON resource. */
export const getJson = <T>(path: string, parse: (value: unknown) => T, options: Options = {}): Promise<T> =>
  requestJson(path, parse, options);

// The error of an answer that is not a success: its message and code, if the daemon sent the one
// error shape of the API, and how long it says to wait, if it does.
async function errorOf(response: Response): Promise<ApiError> {
  const retry = Number(response.headers.get('Retry-After'));
  const extra: { retryAfterS?: number; code?: string } = {};
  if (Number.isInteger(retry) && retry > 0) {
    extra.retryAfterS = retry;
  }
  try {
    const body = (await response.json()) as { error?: { message?: unknown; code?: unknown } };
    if (typeof body.error?.code === 'string') {
      extra.code = body.error.code;
    }
    if (typeof body.error?.message === 'string') {
      return new ApiError('http', `${response.status}: ${body.error.message}`, response.status, extra);
    }
  } catch {
    // Not the shape of the API (a proxy's page, say): the status is all there is.
  }
  return new ApiError('http', `${response.status} ${response.statusText}`.trim(), response.status, extra);
}

export const getStatus = (options?: Options): Promise<StatusResponse> =>
  getJson('status', parseStatus, options);

export const getVersion = (options?: Options): Promise<VersionResponse> =>
  getJson('version', parseVersion, options);

export const getHealth = (options?: Options): Promise<HealthResponse> =>
  getJson('health', parseHealth, options);
