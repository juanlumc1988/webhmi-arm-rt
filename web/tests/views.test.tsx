// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { act, cleanup, render, screen } from '@testing-library/preact';
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';

import { statusFor } from '../mock/server.mjs';
import { StatusView } from '../src/views/StatusView';
import { SystemView } from '../src/views/SystemView';
import { apiError, hang, json, stubApi } from './fakes';

beforeEach(() => {
  vi.useFakeTimers();
  setHidden(false);
});
afterEach(() => {
  cleanup();
  vi.useRealTimers();
  vi.unstubAllGlobals();
});

// Lets what is pending happen, and time pass.
const settle = (ms = 0) =>
  act(async () => {
    await vi.advanceTimersByTimeAsync(ms);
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

const text = () => document.body.textContent ?? '';
const stateLine = () => screen.getByRole('status').textContent ?? '';

describe('the status view, in each state of the real-time side', () => {
  it('while the first answer is awaited, says it is asking', async () => {
    stubApi(hang);
    render(<StatusView />);
    await settle();
    expect(stateLine()).toBe('Asking the daemon…');
  });

  it('running: the state, how old the status is, every value, formatted', async () => {
    stubApi(() =>
      json({
        rt: { state: 'ok', age_ms: 0.2 },
        status: { commands_applied: 11, commands_rejected: 3, cycle_count: 123456, flags: 5, mode: 2, worst_lateness_ns: 246825 },
        telemetry: { capacity: 1024, dropped: 0, high_water: 40, queued: 7 },
      }),
    );
    render(<StatusView />);
    await settle();

    expect(stateLine()).toContain('Running');
    expect(text()).toContain('The last status was published 0.2 ms ago.');
    expect(text()).toContain('123,456');
    expect(text()).toContain('calibrate (2)');
    expect(text()).toContain('246.8 µs');
    expect(text()).toContain('0x00000005');
    expect(text()).toContain('7 of 1,024 waiting, at most 40');
    expect(text()).toContain('No events lost.');
    expect(screen.getByRole('meter', { name: 'Events waiting' }).getAttribute('value')).toBe('7');
  });

  it('not updating: says so with the age, and that what is shown is the last it published', async () => {
    stubApi(() => json(statusFor('stale', 30_000)));
    render(<StatusView />);
    await settle();
    expect(stateLine()).toContain('Not updating');
    expect(text()).toMatch(/The last status is 35 s old: the real-time side may have stopped/);
    expect(text()).toContain('last values it published');
    expect(text()).toContain('123,456');
  });

  it('waiting: the queue and nothing else', async () => {
    stubApi(() => json(statusFor('waiting', 0)));
    render(<StatusView />);
    await settle();
    expect(stateLine()).toContain('Waiting for the first status');
    expect(text()).toContain('has not published anything yet');
    expect(screen.queryByLabelText('Status')).toBeNull();
    expect(text()).toContain('0 of 1,024 waiting');
  });

  it('not found: no values at all, and what to look at', async () => {
    stubApi(() => json(statusFor('disconnected', 0)));
    render(<StatusView />);
    await settle();
    expect(stateLine()).toContain('Real-time side not found');
    expect(text()).toContain('Is the real-time process running?');
    expect(screen.queryByLabelText('Status')).toBeNull();
    expect(screen.queryByText('Telemetry queue')).toBeNull();
  });

  it('names the state in words and symbol, so that colour is not what carries it', async () => {
    for (const [scenario, symbol] of [['ok', '✔'], ['stale', '▲'], ['waiting', '…'], ['disconnected', '✖']] as const) {
      stubApi(() => json(statusFor(scenario, 10_000)));
      const view = render(<StatusView />);
      await settle();
      expect(stateLine()).toContain(symbol);
      view.unmount();
    }
  });

  it('warns about events lost, and says how many', async () => {
    const lossy = statusFor('ok', 10_000);
    lossy.telemetry = { ...lossy.telemetry!, dropped: 1234 };
    stubApi(() => json(lossy));
    render(<StatusView />);
    await settle();
    const warning = screen.getByText(/events were lost/);
    expect(warning.textContent).toBe('1,234 events were lost because the queue was full.');
    expect(warning.className).toContain('warning');
  });

  it('shows a mode it does not know as what it is', async () => {
    const odd = statusFor('ok', 10_000);
    odd.status = { ...odd.status!, mode: 7 };
    stubApi(() => json(odd));
    render(<StatusView />);
    await settle();
    expect(text()).toContain('mode 7');
  });
});

describe('the status view when the daemon does not answer', () => {
  it('at first: an alert, not a blank page', async () => {
    stubApi(() => Promise.reject(new TypeError('network')));
    render(<StatusView />);
    await settle();
    expect(screen.getByRole('alert').textContent).toBe('The daemon does not answer (the daemon did not answer).');
  });

  it('after it has: the last values stay, marked as not current, and the banner goes when it answers again', async () => {
    let up = true;
    stubApi(() => (up ? json(statusFor('ok', 10_000)) : Promise.reject(new TypeError('network'))));
    const view = render(<StatusView intervalMs={1000} />);
    await settle();
    expect(screen.queryByRole('alert')).toBeNull();

    up = false;
    await settle(1000);
    expect(screen.getByRole('alert').textContent).toContain('These are the last values it gave.');
    expect(text()).toContain('Control cycles');
    expect(view.container.querySelector('section')?.className).toBe('not-current');

    up = true;
    await settle(1000);
    expect(screen.queryByRole('alert')).toBeNull();
    expect(view.container.querySelector('section')?.className).toBe('');
  });

  it('says what the daemon said when it answers with an error', async () => {
    stubApi(() => apiError(500, 'internal_error', 'the request could not be processed'));
    render(<StatusView />);
    await settle();
    expect(screen.getByRole('alert').textContent).toContain('500: the request could not be processed');
  });

  it('refuses to show what is not what the contract says', async () => {
    stubApi(() => json({ rt: { state: 'ok', age_ms: 1 }, status: null }));
    render(<StatusView />);
    await settle();
    expect(screen.getByRole('alert').textContent).toContain('$.telemetry is missing');
    expect(text()).not.toContain('NaN');
  });
});

describe('the polling', () => {
  it('asks at once and then every interval, and not before', async () => {
    const fetchMock = stubApi(() => json(statusFor('ok', 10_000)));
    render(<StatusView intervalMs={1000} />);
    await settle();
    expect(fetchMock).toHaveBeenCalledTimes(1);
    await settle(999);
    expect(fetchMock).toHaveBeenCalledTimes(1);
    await settle(1);
    expect(fetchMock).toHaveBeenCalledTimes(2);
    await settle(3000);
    expect(fetchMock).toHaveBeenCalledTimes(5);
  });

  it('never has two requests on the way: a slow daemon is not asked again until it has answered', async () => {
    const fetchMock = stubApi(hang);
    render(<StatusView intervalMs={1000} />);
    await settle(3900); // the request has not been given up on yet (4 s)
    expect(fetchMock).toHaveBeenCalledTimes(1);
  });

  it('a request that times out is followed by the next one a whole interval later', async () => {
    const fetchMock = stubApi(hang);
    render(<StatusView intervalMs={1000} />);
    await settle(4000); // the timeout
    expect(screen.getByRole('alert').textContent).toContain('did not answer in time');
    expect(fetchMock).toHaveBeenCalledTimes(1);
    await settle(1000);
    expect(fetchMock).toHaveBeenCalledTimes(2);
  });

  it('takes the interval it is given', async () => {
    const fetchMock = stubApi(() => json(statusFor('ok', 10_000)));
    render(<StatusView intervalMs={250} />);
    await settle(1000);
    expect(fetchMock).toHaveBeenCalledTimes(5);
  });

  it('does not ask while the page is hidden, and asks at once when it is shown', async () => {
    const fetchMock = stubApi(() => json(statusFor('ok', 10_000)));
    render(<StatusView intervalMs={1000} />);
    await settle();
    expect(fetchMock).toHaveBeenCalledTimes(1);

    await visibility(true);
    await settle(30_000);
    expect(fetchMock).toHaveBeenCalledTimes(1);

    await visibility(false);
    expect(fetchMock).toHaveBeenCalledTimes(2);
    await settle(1000);
    expect(fetchMock).toHaveBeenCalledTimes(3);
  });

  it('cancels the request that is on the way when the page is hidden, and does not call that a failure', async () => {
    let signal: AbortSignal | null | undefined;
    const fetchMock = stubApi(hang);
    fetchMock.mockImplementationOnce((_address: unknown, init?: RequestInit) => {
      signal = init?.signal;
      return new Promise<Response>((_resolve, reject) => {
        init?.signal?.addEventListener('abort', () => reject(new DOMException('aborted', 'AbortError')));
      });
    });
    render(<StatusView intervalMs={1000} />);
    await settle();
    expect(signal?.aborted).toBe(false);
    await visibility(true);
    expect(signal?.aborted).toBe(true);
    expect(screen.queryByRole('alert')).toBeNull();
    await settle(10_000);
    expect(fetchMock).toHaveBeenCalledTimes(1);
  });

  it('survives being hidden and shown again before the request that was cancelled has ended', async () => {
    const fetchMock = stubApi(() => json(statusFor('ok', 10_000)));
    render(<StatusView intervalMs={1000} />);
    await settle();
    await act(async () => {
      setHidden(true);
      document.dispatchEvent(new Event('visibilitychange'));
      setHidden(false);
      document.dispatchEvent(new Event('visibilitychange'));
      await vi.advanceTimersByTimeAsync(0);
    });
    const afterwards = fetchMock.mock.calls.length;
    await settle(3000);
    expect(fetchMock.mock.calls.length - afterwards).toBe(3);
  });

  it('has one chain of requests, not two, after the page is hidden and shown while a request is on the way', async () => {
    const fetchMock = stubApi(() => json(statusFor('ok', 10_000)));
    // The first request is still on the way when the page is hidden and shown.
    fetchMock.mockImplementationOnce((_address: unknown, init?: RequestInit) =>
      new Promise<Response>((_resolve, reject) => {
        init?.signal?.addEventListener('abort', () => reject(new DOMException('aborted', 'AbortError')));
      }),
    );
    render(<StatusView intervalMs={1000} />);
    await settle();
    expect(fetchMock).toHaveBeenCalledTimes(1);
    await act(async () => {
      setHidden(true);
      document.dispatchEvent(new Event('visibilitychange'));
      setHidden(false);
      document.dispatchEvent(new Event('visibilitychange'));
      await vi.advanceTimersByTimeAsync(0);
    });
    const afterwards = fetchMock.mock.calls.length; // the one the page being shown asked for
    await settle(5000);
    expect(fetchMock.mock.calls.length - afterwards).toBe(5);
  });

  it('starts nothing if it is born hidden', async () => {
    setHidden(true);
    const fetchMock = stubApi(() => json(statusFor('ok', 10_000)));
    render(<StatusView intervalMs={1000} />);
    await settle(5000);
    expect(fetchMock).not.toHaveBeenCalled();
    await visibility(false);
    expect(fetchMock).toHaveBeenCalledTimes(1);
  });

  it('stops, and cancels what is on the way, when the view goes away', async () => {
    let signal: AbortSignal | null | undefined;
    const fetchMock = stubApi(hang);
    fetchMock.mockImplementationOnce((_address: unknown, init?: RequestInit) => {
      signal = init?.signal;
      return new Promise<Response>(() => {});
    });
    const view = render(<StatusView intervalMs={1000} />);
    await settle();
    view.unmount();
    expect(signal?.aborted).toBe(true);
    await settle(10_000);
    expect(fetchMock).toHaveBeenCalledTimes(1);
    expect(vi.getTimerCount()).toBe(0);
  });

  it('takes its listener off the page when the view goes away', async () => {
    stubApi(() => json(statusFor('ok', 10_000)));
    const added = vi.spyOn(document, 'addEventListener');
    const removed = vi.spyOn(document, 'removeEventListener');
    const view = render(<StatusView intervalMs={1000} />);
    await settle();
    const listener = added.mock.calls.find((c) => c[0] === 'visibilitychange')?.[1];
    expect(listener).toBeDefined();
    view.unmount();
    expect(removed.mock.calls.some((c) => c[0] === 'visibilitychange' && c[1] === listener)).toBe(true);
    added.mockRestore();
    removed.mockRestore();
  });

  it('does not leave a listener behind that would start it again', async () => {
    const fetchMock = stubApi(() => json(statusFor('ok', 10_000)));
    const view = render(<StatusView intervalMs={1000} />);
    await settle();
    view.unmount();
    const calls = fetchMock.mock.calls.length;
    await visibility(true);
    await visibility(false);
    expect(fetchMock.mock.calls.length).toBe(calls);
  });
});

describe('the system view', () => {
  const version = { api: 'v1', bridge: { major: 1, minor: 0 }, version: '1.2.3' };

  it('shows what is running', async () => {
    const fetchMock = stubApi((path) => json(path === 'version' ? version : { status: 'ok' }));
    render(<SystemView />);
    await settle();
    expect(text()).toContain('1.2.3');
    expect(text()).toContain('v1');
    expect(text()).toContain('1.0');
    expect(text()).toContain('answering');
    expect(fetchMock.mock.calls.map((c) => c[0]).sort()).toEqual(['api/v1/health', 'api/v1/version']);
  });

  it('asks rarely, because what is running changes only when the daemon is replaced', async () => {
    const fetchMock = stubApi((path) => json(path === 'version' ? version : { status: 'ok' }));
    render(<SystemView />);
    await settle(9000);
    expect(fetchMock).toHaveBeenCalledTimes(2); // version and health, once
    await settle(1000);
    expect(fetchMock).toHaveBeenCalledTimes(4);
  });

  it('says the daemon does not answer, and keeps what it last said', async () => {
    let up = true;
    stubApi((path) => (up ? json(path === 'version' ? version : { status: 'ok' }) : Promise.reject(new TypeError('x'))));
    render(<SystemView intervalMs={1000} />);
    await settle();
    up = false;
    await settle(1000);
    expect(screen.getByRole('alert').textContent).toContain('This is what it last said.');
    expect(text()).toContain('1.2.3');
    expect(text()).toContain('not answering');
  });

  it('is an alert and not a blank page when it never has', async () => {
    stubApi(() => Promise.reject(new TypeError('x')));
    render(<SystemView />);
    await settle();
    expect(screen.getByRole('alert')).toBeTruthy();
  });
});
