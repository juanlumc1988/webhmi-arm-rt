// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { useCallback, useEffect, useRef, useState } from 'preact/hooks';

import { getSession, login, logout } from '../api/auth';
import { onUnauthorized } from '../api/client';
import { ApiError } from '../api/types';
import type { Session } from '../api/types';

/** How often a session is asked about while the page is shown: it is also a use of it. */
export const CHECK_EVERY_MS = 60_000;
/** How soon the daemon is asked again when it did not answer the first question. */
export const RETRY_EVERY_MS = 5_000;

export type SessionState =
  | { phase: 'checking' }
  /** There is no session: the form. `notice` says why, if it was one that ended. */
  | { phase: 'login'; notice: string | null }
  | { phase: 'ready'; session: Session }
  /** The daemon did not answer the first question, so it is not known whether a login is needed. */
  | { phase: 'unreachable'; error: ApiError };

export interface UseSession {
  state: SessionState;
  /** Rejects with the ApiError of a login that was refused. */
  signIn(user: string, password: string): Promise<void>;
  signOut(): Promise<void>;
  /** Asks the daemon again, without waiting for the time. */
  retry(): void;
}

const ENDED = 'Your session has ended. Sign in again.';

/**
 * Who is using the page, as the daemon says.
 *
 *  - It asks first, and shows a form only when the daemon says there is no session (and nothing
 *    when there is no login at all: `auth` is `none`).
 *  - A 401 to any request of the page, and a WebSocket closed because its session ended, make it
 *    ask again, and a session that is gone sends the person back to the form.
 *  - While the page is shown it asks once a minute, which is a use of the session: one that is
 *    only watching the telemetry has the WebSocket's pings, and this finds out it ended.
 *  - It is not asked while the page is hidden, and it is asked at once when it is shown again.
 */
export function useSession(): UseSession {
  const [state, setState] = useState<SessionState>({ phase: 'checking' });
  const current = useRef(state);
  current.current = state;
  const generation = useRef(0);

  const check = useCallback(async () => {
    const mine = ++generation.current;
    try {
      const session = await getSession();
      if (mine !== generation.current) {
        return; // something later has decided
      }
      if (session === null) {
        setState({ phase: 'login', notice: current.current.phase === 'ready' ? ENDED : null });
      } else {
        setState((was) =>
          // The same person: the page is left as it was (no redraw of what is shown).
          was.phase === 'ready' && was.session.user === session.user && was.session.role === session.role
            ? was
            : { phase: 'ready', session },
        );
      }
    } catch (error) {
      if (mine !== generation.current) {
        return;
      }
      // A session that was there is still taken to be: the daemon not answering for a moment says
      // nothing about it, and the views say the daemon does not answer.
      if (current.current.phase !== 'ready') {
        setState({
          phase: 'unreachable',
          error: error instanceof ApiError ? error : new ApiError('unexpected', String(error)),
        });
      }
    }
  }, []);

  useEffect(() => {
    void check();
    const unsubscribe = onUnauthorized(() => void check());
    return unsubscribe;
  }, [check]);

  // Asking again: every minute when there is a login, every few seconds while the daemon does not
  // answer, and at once when the page is shown.
  useEffect(() => {
    const interval =
      state.phase === 'unreachable'
        ? RETRY_EVERY_MS
        : state.phase === 'ready' && state.session.auth === 'password'
          ? CHECK_EVERY_MS
          : 0;
    if (interval === 0) {
      return;
    }
    const timer = setInterval(() => {
      if (!document.hidden) {
        void check();
      }
    }, interval);
    const onVisibility = () => {
      if (!document.hidden) {
        void check();
      }
    };
    document.addEventListener('visibilitychange', onVisibility);
    return () => {
      clearInterval(timer);
      document.removeEventListener('visibilitychange', onVisibility);
    };
  }, [state.phase, state.phase === 'ready' ? state.session.auth : '', check]);

  const signIn = useCallback(async (user: string, password: string) => {
    const session = await login(user, password);
    generation.current += 1; // a check that was in flight is of before
    setState({ phase: 'ready', session });
  }, []);

  const signOut = useCallback(async () => {
    generation.current += 1;
    try {
      await logout();
    } catch {
      // The session ends by itself if this did not reach the daemon; the person asked to leave.
    }
    setState({ phase: 'login', notice: null });
  }, []);

  const retry = useCallback(() => void check(), [check]);

  return { state, signIn, signOut, retry };
}
