// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { act, cleanup, render, screen } from '@testing-library/preact';
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';

import { PAUSED_AFTER_MS } from '../src/api/telemetryClient';
import { REDRAW_EVERY_MS } from '../src/hooks/useTelemetry';
import { TelemetryView } from '../src/views/TelemetryView';
import { FakeWebSocket, asWebSocket, frame } from './fake-websocket';

const URL = 'ws://127.0.0.1:8080/api/v1/telemetry';

beforeEach(() => {
  vi.useFakeTimers();
  FakeWebSocket.reset();
  setHidden(false);
});
afterEach(() => {
  cleanup();
  vi.useRealTimers();
});

function setHidden(hidden: boolean) {
  Object.defineProperty(document, 'hidden', { configurable: true, get: () => hidden });
}
const visibility = (hidden: boolean) =>
  act(async () => {
    setHidden(hidden);
    document.dispatchEvent(new Event('visibilitychange'));
    await vi.advanceTimersByTimeAsync(0);
  });

const show = (redrawEveryMs = 0) => render(<TelemetryView url={URL} WebSocketImpl={asWebSocket} redrawEveryMs={redrawEveryMs} random={() => 0} />);
const advance = (ms: number) => act(async () => { await vi.advanceTimersByTimeAsync(ms); });
const open = () => act(() => { FakeWebSocket.last.open(); });
const receive = (text: string) => act(() => { FakeWebSocket.last.receive(text); });
const end = (code: number) => act(() => { FakeWebSocket.last.end(code); });

const status = () => screen.getByRole('status');
const condition = () => status().getAttribute('data-condition');
const text = () => document.body.textContent ?? '';
const rows = () => [...document.querySelectorAll('table[aria-label="Signals"] tbody tr')].map((r) => r.textContent);

describe('the telemetry view, in each condition of the stream', () => {
  it('while it connects, says so', () => {
    show();
    expect(condition()).toBe('connecting');
    expect(status().textContent).toContain('Connecting');
    expect(text()).toContain('Connecting to the daemon');
    expect(document.querySelector('table')).toBeNull();
  });

  it('connected and with nothing yet, says it is waiting for the first message', async () => {
    show();
    await open();
    expect(condition()).toBe('connecting');
    expect(text()).toContain('Waiting for the first message');
  });

  it('receiving: the latest value of each signal, grouped, with a line of the last ones, and the counters of the stream', async () => {
    show();
    await open();
    await receive(frame(1, [[1, 1234567], [2, -5]]));
    await receive(frame(2, [[1, 1234568], [2, -6]], { rt_dropped: 2 }));
    expect(condition()).toBe('receiving');
    expect(status().textContent).toContain('Receiving');
    expect(status().className).toContain('state-ok');
    expect(rows()[0]).toContain('1,234,568');
    expect(rows()[1]).toContain('-6');
    expect(document.querySelectorAll('svg.trend polyline')).toHaveLength(2);
    expect(document.querySelector('svg.trend')?.getAttribute('aria-hidden')).toBe('true');
    const stream = document.querySelector('dl[aria-label="Stream"]')?.textContent ?? '';
    expect(stream).toContain('Messages received2');
    expect(stream).toContain('Missed on the way0');
    expect(stream).toContain('Dropped by the real-time side2');
  });

  it('says what it missed, and warns about it', async () => {
    show();
    await open();
    await receive(frame(1));
    await receive(frame(5));
    const stream = document.querySelector('dl[aria-label="Stream"]');
    expect(stream?.textContent).toContain('Missed on the way3');
    expect(stream?.querySelector('.warning')?.textContent).toBe('3');
  });

  it('paused: it says so, keeps the last values on the screen and marks them as not current; and it clears when a frame comes', async () => {
    show();
    await open();
    await receive(frame(1, [[1, 42]]));
    await advance(PAUSED_AFTER_MS + 1500);
    expect(condition()).toBe('paused');
    expect(status().className).toContain('state-stale');
    expect(text()).toContain('the stream is paused');
    expect(text()).toContain('These are the last values');
    expect(rows()[0]).toContain('42');
    expect(document.querySelector('section')?.className).toContain('not-current');
    await receive(frame(2, [[1, 43]]));
    expect(condition()).toBe('receiving');
    expect(document.querySelector('section')?.className ?? '').not.toContain('not-current');
  });

  it('connected and silent from the start: the real-time side is not producing', async () => {
    show();
    await open();
    await advance(PAUSED_AFTER_MS + 1500);
    expect(condition()).toBe('quiet');
    expect(text()).toContain('the real-time side is not producing events');
  });

  it('lost: it says the connection ended, counts down to the next attempt and keeps the last values', async () => {
    show();
    await open();
    await receive(frame(1, [[1, 42]]));
    await end(1006);
    expect(condition()).toBe('lost');
    expect(status().className).toContain('state-disconnected');
    expect(text()).toContain('Trying again in 1 s (attempt 1)');  // random() is 0: half of a second, rounded up
    expect(rows()[0]).toContain('42');
    await advance(500);
    expect(FakeWebSocket.instances).toHaveLength(2);
    expect(condition()).toBe('connecting');
  });

  it('counts the seconds down, in whole seconds, while it waits', async () => {
    show();
    await end(1006);  // never opened: the whole delay, a second
    expect(text()).toContain('Trying again in 1 s (attempt 1)');
    await advance(1000);
    await end(1006);
    expect(text()).toContain('Trying again in 2 s (attempt 2)');
    await advance(1000);
    expect(text()).toContain('Trying again in 1 s (attempt 2)');
  });

  it('failed: it says why, and does not try again', async () => {
    show();
    await open();
    await end(1008);
    expect(condition()).toBe('failed');
    expect(text()).toContain('1008');
    await advance(120_000);
    expect(FakeWebSocket.instances).toHaveLength(1);
  });
});

describe('the cost of the view', () => {
  it('is redrawn for what arrives no more often than it is asked to, with the latest', async () => {
    show(REDRAW_EVERY_MS);
    await open();
    await advance(REDRAW_EVERY_MS);
    for (let i = 1; i <= 20; i++) {
      await receive(frame(i, [[1, i]]));
    }
    expect(rows()).toEqual([]);
    await advance(REDRAW_EVERY_MS);
    expect(rows()[0]).toContain('20');
    await receive(frame(21, [[1, 21]]));
    expect(rows()[0]).toContain('20');
    await advance(REDRAW_EVERY_MS);
    expect(rows()[0]).toContain('21');
  });

  it('closes the connection when the page is hidden and opens one when it is shown again', async () => {
    show();
    await open();
    await receive(frame(1));
    const first = FakeWebSocket.last;
    await visibility(true);
    expect(first.closedWith).toBe(1000);
    await advance(60_000);
    expect(FakeWebSocket.instances).toHaveLength(1);
    await visibility(false);
    expect(FakeWebSocket.instances).toHaveLength(2);
    expect(condition()).toBe('connecting');
    await open();
    await receive(frame(2));
    expect(condition()).toBe('receiving');
  });

  it('is not connected at all if it is born in a hidden page', async () => {
    setHidden(true);
    show();
    await advance(1000);
    expect(FakeWebSocket.instances).toHaveLength(0);
    await visibility(false);
    expect(FakeWebSocket.instances).toHaveLength(1);
  });

  it('closes the connection and stops the clocks when the view goes away', async () => {
    const view = show();
    await open();
    const socket = FakeWebSocket.last;
    view.unmount();
    expect(socket.closedWith).toBe(1000);
    await advance(120_000);
    expect(FakeWebSocket.instances).toHaveLength(1);
    expect(vi.getTimerCount()).toBe(0);
  });
});
