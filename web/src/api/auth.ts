// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { requestJson } from './client';
import { parseCommandAccepted, parseLoggedOut, parseSession } from './parse';
import { ApiError } from './types';
import type { CommandAccepted, CommandRequest, Session } from './types';

interface Options {
  signal?: AbortSignal;
}

/**
 * Who is asking: the session of the cookie, or `null` if there is none (the daemon says 401).
 * Without a login (`auth` is `none`) it is the anonymous role, and it is never `null`.
 */
export async function getSession(options: Options = {}): Promise<Session | null> {
  try {
    return await requestJson('auth/session', parseSession, { ...options, announce401: false });
  } catch (error) {
    if (error instanceof ApiError && error.status === 401) {
      return null;
    }
    throw error;
  }
}

/** Starts a session. A wrong user or password is an ApiError with status 401. */
export const login = (user: string, password: string, options: Options = {}): Promise<Session> =>
  requestJson('auth/login', parseSession, {
    ...options,
    method: 'POST',
    body: { user, password },
    announce401: false,
  });

/** Ends the session; the daemon clears the cookie. */
export const logout = (options: Options = {}): Promise<true> =>
  requestJson('auth/logout', parseLoggedOut, { ...options, method: 'POST', body: {}, announce401: false });

/** Sends a command to the real-time side. It says only that it was queued, and the id it has. */
export const sendCommand = (command: CommandRequest, options: Options = {}): Promise<CommandAccepted> =>
  requestJson('commands', parseCommandAccepted, { ...options, method: 'POST', body: command });
