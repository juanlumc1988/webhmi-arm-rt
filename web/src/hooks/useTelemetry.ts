// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { useEffect, useState } from 'preact/hooks';

import { telemetryUrl } from '../api/telemetry';
import { INITIAL_SNAPSHOT, TelemetryConnection } from '../api/telemetryClient';
import type { Options, TelemetrySnapshot } from '../api/telemetryClient';

/** The most often the view is redrawn for what arrives: the stream can be fifty frames a second. */
export const REDRAW_EVERY_MS = 250;

export interface UseTelemetryOptions extends Partial<Options> {
  redrawEveryMs?: number;
}

/**
 * Follows the telemetry while the view is there and the page is shown.
 *
 *  - The connection is closed while the page is hidden, and opened again when it is shown, as the
 *    polling is: nobody is looking, and the daemon has no one to send to.
 *  - It is closed when the view goes away.
 *  - The view is redrawn at most every `redrawEveryMs`, with the latest of what arrived: at 50
 *    frames a second a page that drew each would be the heaviest thing on a small board.
 */
export function useTelemetry(options: UseTelemetryOptions = {}): TelemetrySnapshot {
  const [snapshot, setSnapshot] = useState<TelemetrySnapshot>(INITIAL_SNAPSHOT);
  const { redrawEveryMs = REDRAW_EVERY_MS, WebSocketImpl, random } = options;
  const url = options.url ?? telemetryUrl(window.location);

  useEffect(() => {
    let latest: TelemetrySnapshot | undefined;
    let timer: ReturnType<typeof setTimeout> | undefined;
    let last = -Infinity;

    const flush = () => {
      timer = undefined;
      last = Date.now();
      if (latest !== undefined) {
        setSnapshot(latest);
      }
    };
    const connection = new TelemetryConnection(
      {
        url,
        ...(WebSocketImpl !== undefined ? { WebSocketImpl } : {}),
        ...(random !== undefined ? { random } : {}),
      },
      (next) => {
        latest = next;
        if (timer !== undefined) {
          return;
        }
        const wait = Math.max(0, last + redrawEveryMs - Date.now());
        if (wait === 0) {
          flush();
        } else {
          timer = setTimeout(flush, wait);
        }
      },
    );

    const onVisibility = () => {
      if (document.hidden) {
        connection.stop();
      } else {
        connection.start();
      }
    };
    document.addEventListener('visibilitychange', onVisibility);
    if (!document.hidden) {
      connection.start();
    }
    return () => {
      document.removeEventListener('visibilitychange', onVisibility);
      clearTimeout(timer);
      connection.stop();
    };
  }, [url, redrawEveryMs, WebSocketImpl, random]);

  return snapshot;
}
