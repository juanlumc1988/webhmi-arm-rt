// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { useEffect, useState } from 'preact/hooks';

import type { TelemetrySnapshot } from '../api/telemetryClient';
import { formatAge, formatCount } from '../format';
import { useTelemetry } from '../hooks/useTelemetry';
import type { UseTelemetryOptions } from '../hooks/useTelemetry';

// What each condition says. The symbol and the words carry it; the colour (the classes of the
// status view's states) only adds to them.
type Condition = 'receiving' | 'paused' | 'quiet' | 'connecting' | 'lost' | 'failed';

function conditionOf(t: TelemetrySnapshot): Condition {
  switch (t.phase) {
    case 'failed':
      return 'failed';
    case 'retrying':
      return 'lost';
    case 'open':
      if (t.paused) {
        return t.frame === null ? 'quiet' : 'paused';
      }
      return t.frame === null ? 'connecting' : 'receiving';
    case 'connecting':
    case 'stopped':
      return 'connecting';
  }
}

const LOOK: Record<Condition, { symbol: string; title: string; css: string }> = {
  receiving: { symbol: '✔', title: 'Receiving', css: 'state-ok' },
  paused: { symbol: '▲', title: 'Paused', css: 'state-stale' },
  quiet: { symbol: '▲', title: 'Nothing arrives', css: 'state-stale' },
  connecting: { symbol: '…', title: 'Connecting', css: 'state-waiting' },
  lost: { symbol: '✖', title: 'Connection lost', css: 'state-disconnected' },
  failed: { symbol: '✖', title: 'Cannot follow the daemon', css: 'state-disconnected' },
};

/** The time of `now` a view that counts seconds is redrawn: only while there is something to count. */
function useClock(everyMs: number | null): number {
  const [now, setNow] = useState(() => Date.now());
  useEffect(() => {
    if (everyMs === null) {
      return undefined;
    }
    setNow(Date.now());
    const timer = setInterval(() => setNow(Date.now()), everyMs);
    return () => clearInterval(timer);
  }, [everyMs]);
  return now;
}

function seconds(ms: number): string {
  return `${Math.max(0, Math.ceil(ms / 1000))} s`;
}

function explanation(t: TelemetrySnapshot, condition: Condition, now: number): string {
  switch (condition) {
    case 'receiving':
      return 'The latest value of each signal, as the real-time side produced it.';
    case 'paused':
      return `Nothing has arrived for ${formatAge(now - (t.frameAt ?? now))}: the stream is paused (the real-time side stopped, or produces nothing). These are the last values.`;
    case 'quiet':
      return 'Connected, and nothing has arrived: the real-time side is not producing events.';
    case 'connecting':
      return t.phase === 'open' ? 'Connected. Waiting for the first message.' : 'Connecting to the daemon…';
    case 'lost':
      return `The connection ended. Trying again in ${seconds((t.retryAt ?? now) - now)} (attempt ${t.attempt}). These are the last values.`;
    case 'failed':
      return t.failure ?? 'The daemon refused this page.';
  }
}

/** A line of the last values of a signal, as small as can be told from the numbers beside it. */
function Trend({ values }: { values: readonly number[] }) {
  const width = 120;
  const height = 24;
  if (values.length < 2) {
    return null;
  }
  const low = Math.min(...values);
  const high = Math.max(...values);
  const span = high - low;
  const points = values
    .map((v, i) => {
      const x = (i / (values.length - 1)) * width;
      const y = span === 0 ? height / 2 : height - 2 - ((v - low) / span) * (height - 4);
      return `${x.toFixed(1)},${y.toFixed(1)}`;
    })
    .join(' ');
  return (
    <svg class="trend" viewBox={`0 0 ${width} ${height}`} width={width} height={height} aria-hidden="true">
      <polyline points={points} fill="none" stroke="currentColor" stroke-width="1.5" />
    </svg>
  );
}

export function TelemetryView(options: UseTelemetryOptions) {
  const t = useTelemetry(options);
  const condition = conditionOf(t);
  const counting = condition === 'lost' || condition === 'paused';
  const now = useClock(counting ? 1000 : null);
  const { symbol, title, css } = LOOK[condition];
  const { frame } = t;

  return (
    <section aria-labelledby="telemetry-title" class={condition === 'receiving' ? undefined : 'not-current'}>
      <h2 id="telemetry-title">Telemetry</h2>

      <p role="status" class={`state ${css}`} data-condition={condition}>
        <span aria-hidden="true" class="symbol">{symbol}</span> <strong>{title}</strong>
      </p>
      <p>{explanation(t, condition, now)}</p>

      {frame !== null && (
        <table aria-label="Signals" class="signals">
          <thead>
            <tr>
              <th scope="col">Signal</th>
              <th scope="col">Value</th>
              <th scope="col">Last values</th>
            </tr>
          </thead>
          <tbody>
            {frame.signals.map((signal) => (
              <tr key={signal.id}>
                <th scope="row">{signal.id}</th>
                <td class="number">{formatCount(signal.value)}</td>
                <td><Trend values={t.history[signal.id] ?? []} /></td>
              </tr>
            ))}
          </tbody>
        </table>
      )}

      {frame !== null && (
        <dl class="values" aria-label="Stream">
          <div><dt>Messages received</dt><dd>{formatCount(t.frames)}</dd></div>
          <div><dt>Missed on the way</dt><dd class={t.missed > 0 ? 'warning' : undefined}>{formatCount(t.missed)}</dd></div>
          <div><dt>Dropped by the real-time side</dt><dd class={(t.rtDropped ?? 0) > 0 ? 'warning' : undefined}>{formatCount(t.rtDropped ?? 0)}</dd></div>
          <div><dt>Round trip</dt><dd>{t.rttMs === null ? '—' : formatAge(t.rttMs)}</dd></div>
        </dl>
      )}
    </section>
  );
}
