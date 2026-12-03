// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { act, cleanup, fireEvent, render, screen } from '@testing-library/preact';
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';

import { statusFor } from '../mock/server.mjs';
import { ApiError } from '../src/api/types';
import { commandProblem, ControlView } from '../src/views/ControlView';
import { SIGNED_IN, answer, apiError, json, stubApi } from './fakes';

beforeEach(() => {
  vi.useFakeTimers();
});
afterEach(() => {
  cleanup();
  vi.useRealTimers();
  vi.unstubAllGlobals();
});

const settle = async () => {
  await act(async () => {
    await vi.advanceTimersByTimeAsync(0);
  });
};

const operator = SIGNED_IN('ana', 'operator');
const viewer = SIGNED_IN('bob', 'viewer');

// A daemon whose status is `scenario`'s and that answers a command as `command` says.
function daemon(command: () => Response | Promise<Response> = () => json({ id: 7 }, 202), scenario = 'ok') {
  return stubApi(
    answer({
      status: () => json(statusFor(scenario, 10_000)),
      commands: command,
    }),
  );
}

const sent = (fetchMock: ReturnType<typeof stubApi>) =>
  fetchMock.mock.calls
    .filter((c) => c[0] === 'api/v1/commands')
    .map((c) => JSON.parse(String((c[1] as RequestInit).body)) as unknown);

const click = async (name: string | RegExp) => {
  await act(async () => {
    fireEvent.click(screen.getByRole('button', { name }));
    await vi.advanceTimersByTimeAsync(0);
  });
};

describe('who may give commands', () => {
  it('shows an operator the controls and what they act on', async () => {
    daemon();
    render(<ControlView session={operator} />);
    await settle();
    expect(screen.getByRole('group', { name: 'Mode' })).toBeTruthy();
    expect(screen.getByRole('button', { name: 'calibrate (2)' })).toBeTruthy();
    expect(screen.getByRole('button', { name: 'Reset' })).toBeTruthy();
    expect(screen.getByText('run (1)', { selector: 'dd' })).toBeTruthy(); // the mode now
    // The button of the mode that is current says so for who cannot see its look.
    expect(screen.getByRole('button', { name: 'run (1)' }).getAttribute('aria-pressed')).toBe('true');
    expect(screen.getByRole('button', { name: 'idle (0)' }).getAttribute('aria-pressed')).toBe('false');
  });

  it('shows a viewer what is happening and says it may not give commands, with nothing to click', async () => {
    daemon();
    render(<ControlView session={viewer} />);
    await settle();
    expect(screen.getByText('Your account can read, but not send commands.')).toBeTruthy();
    expect(screen.queryByRole('button')).toBeNull();
    expect(screen.getByText('run (1)', { selector: 'dd' })).toBeTruthy();
  });
});

describe('a command', () => {
  it('asks first, sends nothing until it is confirmed, and says it was queued', async () => {
    const fetchMock = daemon();
    render(<ControlView session={operator} />);
    await settle();

    await click('calibrate (2)');
    expect(screen.getByRole('alertdialog').textContent).toContain('Set the real-time side to calibrate (2)?');
    expect(sent(fetchMock)).toEqual([]);

    await click('Confirm');
    expect(sent(fetchMock)).toEqual([{ type: 'set_mode', argument: 2 }]);
    expect(screen.queryByRole('alertdialog')).toBeNull();
    expect(screen.getByText(/Queued as command 7/)).toBeTruthy();
  });

  it('is not sent when the question is cancelled', async () => {
    const fetchMock = daemon();
    render(<ControlView session={operator} />);
    await settle();
    await click('safe (3)');
    await click('Cancel');
    expect(screen.queryByRole('alertdialog')).toBeNull();
    expect(sent(fetchMock)).toEqual([]);
  });

  it('resets the counters, after asking too, with no argument', async () => {
    const fetchMock = daemon();
    render(<ControlView session={operator} />);
    await settle();
    await click('Reset');
    expect(screen.getByRole('alertdialog').textContent).toContain('Reset the counters');
    await click('Confirm');
    expect(sent(fetchMock)).toEqual([{ type: 'reset_counters' }]);
  });

  it('cannot be asked for twice at once: the controls are off while one is waiting to be confirmed or sent', async () => {
    let finish: (r: Response) => void = () => undefined;
    const fetchMock = daemon(() => new Promise<Response>((resolve) => { finish = resolve; }));
    render(<ControlView session={operator} />);
    await settle();
    await click('idle (0)');
    expect((screen.getByRole('button', { name: 'safe (3)' }) as HTMLButtonElement).closest('fieldset')?.disabled).toBe(true);
    await click('Confirm');
    expect(screen.getByText('Sending…')).toBeTruthy();
    expect((screen.getByRole('button', { name: 'safe (3)' }) as HTMLButtonElement).closest('fieldset')?.disabled).toBe(true);
    expect(sent(fetchMock)).toHaveLength(1);
    await act(async () => {
      finish(json({ id: 9 }, 202));
      await vi.advanceTimersByTimeAsync(0);
    });
    expect(screen.getByText(/Queued as command 9/)).toBeTruthy();
    expect((screen.getByRole('button', { name: 'safe (3)' }) as HTMLButtonElement).closest('fieldset')?.disabled).toBe(false);
  });

  it('moves the focus to the question, so that the keyboard goes where the decision is', async () => {
    daemon();
    render(<ControlView session={operator} />);
    await settle();
    await click('idle (0)');
    expect(document.activeElement?.textContent).toBe('Confirm');
  });

  it('says what became of a command that was not queued, in words for the person', async () => {
    const cases: Array<[Response, string]> = [
      [new Response(JSON.stringify({ error: { code: 'queue_full', message: 'x' } }), { status: 503, headers: { 'Retry-After': '1' } }), 'The real-time side is not taking commands as fast as they come. Nothing was sent: try again.'],
      [new Response(JSON.stringify({ error: { code: 'rt_unavailable', message: 'x' } }), { status: 503, headers: { 'Retry-After': '1' } }), 'The real-time side is not running. Nothing was sent.'],
      [apiError(403, 'forbidden', 'this is not allowed'), 'Your account may read, but not send commands.'],
      [apiError(400, 'invalid_command', 'argument out of range'), 'The command was not sent: 400: argument out of range'],
    ];
    for (const [response, words] of cases) {
      cleanup();
      daemon(() => response.clone());
      render(<ControlView session={operator} />);
      await settle();
      await click('idle (0)');
      await click('Confirm');
      expect(screen.getByRole('alert').textContent, words).toBe(words);
    }
  });

  it('says the daemon did not answer when it did not', async () => {
    daemon(() => Promise.reject(new TypeError('failed to fetch')));
    render(<ControlView session={operator} />);
    await settle();
    await click('idle (0)');
    await click('Confirm');
    expect(screen.getByRole('alert').textContent).toContain('The command was not sent');
  });
});

describe('a real-time side that is not running', () => {
  it('has controls that are off, and says why, for every state but the one that runs', async () => {
    for (const scenario of ['stale', 'waiting', 'disconnected']) {
      cleanup();
      daemon(undefined, scenario);
      render(<ControlView session={operator} />);
      await settle();
      expect(screen.getByText(/a command would not be queued/), scenario).toBeTruthy();
      for (const button of screen.getAllByRole('button')) {
        expect((button as HTMLButtonElement).disabled, `${scenario}: ${button.textContent}`).toBe(true);
      }
    }
  });
});

describe('what a command that was not queued is told as', () => {
  it('is never the raw message of something that is not an ApiError', () => {
    expect(commandProblem(new Error('secret'))).toBe('The command was not sent.');
    expect(commandProblem(new ApiError('http', '401: x', 401))).toBe('Your session has ended.');
  });
});
