// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { getHealth, getVersion } from '../api/client';
import { usePolling } from '../hooks/usePolling';

/** How often what is running is asked for: it changes only when the daemon is replaced. */
export const SYSTEM_INTERVAL_MS = 10_000;

export function SystemView({ intervalMs = SYSTEM_INTERVAL_MS }: { intervalMs?: number }) {
  const { data, error } = usePolling(
    async (signal) => {
      const [version] = await Promise.all([getVersion({ signal }), getHealth({ signal })]);
      return version;
    },
    intervalMs,
  );

  if (data === null) {
    return error === null ? (
      <p role="status">Asking the daemon…</p>
    ) : (
      <p role="alert" class="banner banner-error">
        The daemon does not answer ({error.message}).
      </p>
    );
  }

  return (
    <section aria-labelledby="system-title" class={error === null ? undefined : 'not-current'}>
      <h2 id="system-title">What is running</h2>
      {error !== null && (
        <p role="alert" class="banner banner-error">
          The daemon does not answer ({error.message}). This is what it last said.
        </p>
      )}
      <dl class="values" aria-label="Versions">
        <div><dt>Program</dt><dd>{data.version}</dd></div>
        <div><dt>API</dt><dd>{data.api}</dd></div>
        <div><dt>Real-time bridge</dt><dd>{data.bridge.major}.{data.bridge.minor}</dd></div>
        <div><dt>Daemon</dt><dd>{error === null ? 'answering' : 'not answering'}</dd></div>
      </dl>
    </section>
  );
}
