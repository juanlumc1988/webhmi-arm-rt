// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { getStatus } from '../api/client';
import type { RtState, StatusResponse } from '../api/types';
import { formatAge, formatCount, formatFlags, formatMode, formatNanoseconds } from '../format';
import { usePolling } from '../hooks/usePolling';

/** How often the status is asked for, in milliseconds. */
export const STATUS_INTERVAL_MS = 1000;

// What each state says. The symbol and the words carry it; the colour only adds to
// them, so nothing depends on seeing a colour.
const STATES: Record<RtState, { symbol: string; title: string }> = {
  ok: { symbol: '✔', title: 'Running' },
  stale: { symbol: '▲', title: 'Not updating' },
  waiting: { symbol: '…', title: 'Waiting for the first status' },
  disconnected: { symbol: '✖', title: 'Real-time side not found' },
};

function explanation(status: StatusResponse): string {
  const { state, age_ms: age } = status.rt;
  switch (state) {
    case 'ok':
      return age === null ? 'The real-time side is publishing its status.' : `The last status was published ${formatAge(age)} ago.`;
    case 'stale':
      return `${age === null ? 'The last status is old' : `The last status is ${formatAge(age)} old`}: the real-time side may have stopped. These are the last values it published.`;
    case 'waiting':
      return 'Its shared memory is there, but the real-time side has not published anything yet.';
    case 'disconnected':
      return 'Its shared memory cannot be found. Is the real-time process running?';
  }
}

export function StatusView({ intervalMs = STATUS_INTERVAL_MS }: { intervalMs?: number }) {
  const { data, error } = usePolling((signal) => getStatus({ signal }), intervalMs);

  if (data === null) {
    return error === null ? (
      <p role="status">Asking the daemon…</p>
    ) : (
      <p role="alert" class="banner banner-error">
        The daemon does not answer ({error.message}).
      </p>
    );
  }

  const { symbol, title } = STATES[data.rt.state];
  return (
    <section aria-labelledby="status-title" class={error === null ? undefined : 'not-current'}>
      <h2 id="status-title">Real-time side</h2>

      {error !== null && (
        <p role="alert" class="banner banner-error">
          The daemon does not answer ({error.message}). These are the last values it gave.
        </p>
      )}

      <p role="status" class={`state state-${data.rt.state}`}>
        <span aria-hidden="true" class="symbol">{symbol}</span> <strong>{title}</strong>
      </p>
      <p>{explanation(data)}</p>

      {data.status !== null && (
        <dl class="values" aria-label="Status">
          <div><dt>Control cycles</dt><dd>{formatCount(data.status.cycle_count)}</dd></div>
          <div><dt>Mode</dt><dd>{formatMode(data.status.mode)}</dd></div>
          <div><dt>Worst wake-up lateness</dt><dd>{formatNanoseconds(data.status.worst_lateness_ns)}</dd></div>
          <div><dt>Flags</dt><dd>{formatFlags(data.status.flags)}</dd></div>
          <div><dt>Commands applied</dt><dd>{formatCount(data.status.commands_applied)}</dd></div>
          <div><dt>Commands rejected</dt><dd>{formatCount(data.status.commands_rejected)}</dd></div>
        </dl>
      )}

      {data.telemetry !== null && (
        <>
          <h3>Telemetry queue</h3>
          <p>
            <meter
              min={0}
              max={Math.max(data.telemetry.capacity, 1)}
              value={Math.min(data.telemetry.queued, Math.max(data.telemetry.capacity, 1))}
              aria-label="Events waiting"
            />{' '}
            {formatCount(data.telemetry.queued)} of {formatCount(data.telemetry.capacity)} waiting, at most{' '}
            {formatCount(data.telemetry.high_water)}
          </p>
          <p class={data.telemetry.dropped > 0 ? 'warning' : undefined}>
            {data.telemetry.dropped > 0
              ? `${formatCount(data.telemetry.dropped)} events were lost because the queue was full.`
              : 'No events lost.'}
          </p>
        </>
      )}
    </section>
  );
}
