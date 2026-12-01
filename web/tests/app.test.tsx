// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { act, cleanup, render, screen } from '@testing-library/preact';
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';

import { statusFor } from '../mock/server.mjs';
import { App } from '../src/App';
import { json, stubApi } from './fakes';

beforeEach(() => {
  vi.useFakeTimers();
  window.location.hash = '';
  stubApi((path) =>
    json(
      path === 'status'
        ? statusFor('ok', 10_000)
        : path === 'version'
          ? { api: 'v1', bridge: { major: 1, minor: 0 }, version: '1.2.3' }
          : { status: 'ok' },
    ),
  );
});
afterEach(() => {
  cleanup();
  vi.useRealTimers();
  vi.unstubAllGlobals();
  window.location.hash = '';
});

const settle = () =>
  act(async () => {
    await vi.advanceTimersByTimeAsync(0);
  });

// Changes the address, as the person does, and lets the view that is then shown ask
// its first question and get the answer.
const goTo = async (hash: string) => {
  await act(async () => {
    window.location.hash = hash;
    window.dispatchEvent(new HashChangeEvent('hashchange'));
    await vi.advanceTimersByTimeAsync(0);
  });
  await settle();
};

const current = () => screen.getAllByRole('link').filter((l) => l.getAttribute('aria-current') === 'page').map((l) => l.textContent);

describe('the application', () => {
  it('opens on the status', async () => {
    render(<App />);
    await settle();
    expect(screen.getByRole('heading', { name: 'Real-time side' })).toBeTruthy();
    expect(current()).toEqual(['Status']);
  });

  it('has a navigation with a name, and one link for each view', () => {
    render(<App />);
    const nav = screen.getByRole('navigation', { name: 'Views' });
    expect(nav.querySelectorAll('a').length).toBe(3);
    expect([...nav.querySelectorAll('a')].map((a) => a.getAttribute('href'))).toEqual(['#/status', '#/telemetry', '#/system']);
  });

  it('follows the address: a view in it is the view shown, and the link says so', async () => {
    render(<App />);
    await goTo('#/system');
    expect(screen.getByRole('heading', { name: 'What is running' })).toBeTruthy();
    expect(current()).toEqual(['System']);
    await goTo('#/status');
    expect(screen.getByRole('heading', { name: 'Real-time side' })).toBeTruthy();
    expect(current()).toEqual(['Status']);
  });

  it('is born on the view that is in the address', async () => {
    window.location.hash = '#/system';
    render(<App />);
    await settle();
    expect(screen.getByRole('heading', { name: 'What is running' })).toBeTruthy();
  });

  it('shows the first view for an address that is not one', async () => {
    for (const hash of ['#/nothing', '#/', '#', '#/status/extra', '#/SYSTEM', '#/__proto__']) {
      cleanup();
      window.location.hash = hash;
      render(<App />);
      await settle();
      expect(current(), hash).toEqual(['Status']);
    }
  });

  it('stops asking for the status when the other view is shown, and starts when it is back', async () => {
    const fetchMock = stubApi((path) => json(path === 'status' ? statusFor('ok', 10_000) : path === 'version' ? { api: 'v1', bridge: { major: 1, minor: 0 }, version: '1' } : { status: 'ok' }));
    render(<App />);
    await settle();
    await goTo('#/system');
    const statusCalls = () => fetchMock.mock.calls.filter((c) => c[0] === 'api/v1/status').length;
    const before = statusCalls();
    await act(async () => { await vi.advanceTimersByTimeAsync(5000); });
    expect(statusCalls()).toBe(before);
    await goTo('#/status');
    expect(statusCalls()).toBe(before + 1);
  });
});
