// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { useEffect, useRef, useState } from 'preact/hooks';

import { ApiError } from '../api/types';

export interface Polled<T> {
  /** The last answer that was good: kept while the daemon does not answer. */
  data: T | null;
  /** Why the last request failed; null if it did not. */
  error: ApiError | null;
}

const asApiError = (error: unknown): ApiError =>
  error instanceof ApiError ? error : new ApiError('unexpected', String(error));

/**
 * Asks `load` every `intervalMs`, and shows the answers.
 *
 *  - The next request is asked for after the last one has ended, never on top of
 *    it, so a slow daemon is not made slower by its own interface.
 *  - Nothing is asked while the page is hidden, and it is asked at once when it
 *    is shown again: a panel nobody is looking at is not a load on the board.
 *  - What the last good answer was is kept while the daemon does not answer, with
 *    the error beside it, so the interface can say the data is not current.
 *  - It stops, and cancels what is in flight, when the view goes away.
 */
export function usePolling<T>(
  load: (signal: AbortSignal) => Promise<T>,
  intervalMs: number,
): Polled<T> {
  const [state, setState] = useState<Polled<T>>({ data: null, error: null });
  const loader = useRef(load);
  loader.current = load;

  useEffect(() => {
    let stopped = false;
    let timer: ReturnType<typeof setTimeout> | undefined;
    // The request whose answer matters: none between requests, and none once the
    // page is hidden (the one that was in flight was cancelled and its end is not
    // to start anything).
    let current: AbortController | undefined;

    const schedule = () => {
      if (!stopped && !document.hidden) {
        timer = setTimeout(() => void tick(), intervalMs);
      }
    };

    const tick = async () => {
      if (stopped) {
        return;
      }
      const request = new AbortController();
      current = request;
      try {
        const data = await loader.current(request.signal);
        if (!stopped && current === request) {
          setState({ data, error: null });
        }
      } catch (error) {
        const failure = asApiError(error);
        // A request we cancelled ourselves (the page was hidden) says nothing
        // about the daemon.
        if (!stopped && current === request && failure.kind !== 'aborted') {
          setState((previous) => ({ data: previous.data, error: failure }));
        }
      }
      if (current === request) {
        current = undefined;
        schedule();
      }
    };

    const onVisibility = () => {
      clearTimeout(timer);
      if (document.hidden) {
        current?.abort();
        current = undefined;
      } else if (current === undefined) {
        void tick();
      }
    };

    document.addEventListener('visibilitychange', onVisibility);
    if (!document.hidden) {
      void tick();
    }
    return () => {
      stopped = true;
      clearTimeout(timer);
      current?.abort();
      document.removeEventListener('visibilitychange', onVisibility);
    };
  }, [intervalMs]);

  return state;
}
