// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { act, cleanup, fireEvent, render, screen } from '@testing-library/preact';
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';

import { App } from '../src/App';
import { CHECK_EVERY_MS, RETRY_EVERY_MS } from '../src/hooks/useSession';
import { NO_LOGIN, SIGNED_IN, answer, apiError, json, stubApi } from './fakes';

beforeEach(() => {
  vi.useFakeTimers();
  window.location.hash = '';
});
afterEach(() => {
  cleanup();
  vi.useRealTimers();
  vi.unstubAllGlobals();
  window.location.hash = '';
});

const settle = async () => {
  await act(async () => {
    await vi.advanceTimersByTimeAsync(0);
  });
};
const advance = (ms: number) =>
  act(async () => {
    await vi.advanceTimersByTimeAsync(ms);
  });

const unauthorized = () => apiError(401, 'unauthorized', 'authentication is required');

type Who = { current: ReturnType<typeof SIGNED_IN> | null };

// A daemon with a login: who is signed in is what `who` holds (null: nobody).
function withLogin(who: Who, extra: Record<string, (p: string) => Response | Promise<Response>> = {}) {
  const base = answer({}, SIGNED_IN());
  return stubApi((path) => {
    if (extra[path] !== undefined) {
      return extra[path]!(path);
    }
    if (path === 'auth/login') {
      who.current = SIGNED_IN('ana', 'operator');
      return json(who.current);
    }
    if (path === 'auth/logout') {
      who.current = null;
      return json({ logged_out: true });
    }
    if (who.current === null && path !== 'health') {
      return unauthorized();
    }
    return path === 'auth/session' ? json(who.current) : base(path);
  });
}

const type = (label: string, value: string) =>
  fireEvent.input(screen.getByLabelText(label), { target: { value } });
const submit = async () => {
  await act(async () => {
    fireEvent.submit(screen.getByRole('form', { name: 'Sign in' }));
    await vi.advanceTimersByTimeAsync(0);
  });
};
const signOut = async () => {
  await act(async () => {
    fireEvent.click(screen.getByRole('button', { name: 'Sign out' }));
    await vi.advanceTimersByTimeAsync(0);
  });
};

describe('without a login', () => {
  it('shows the views at once, and no form and no way to sign out', async () => {
    stubApi(answer({}, NO_LOGIN));
    render(<App />);
    await settle();
    await settle();
    expect(screen.queryByRole('form')).toBeNull();
    expect(screen.queryByRole('button', { name: 'Sign out' })).toBeNull();
    expect(screen.getByRole('heading', { name: 'Real-time side' })).toBeTruthy();
  });
});

describe('with a login', () => {
  it('asks first, and shows the form and nothing of the daemon to someone who is not signed in', async () => {
    const who: Who = { current: null };
    const fetchMock = withLogin(who);
    render(<App />);
    await settle();
    expect(screen.getByRole('form', { name: 'Sign in' })).toBeTruthy();
    expect(screen.queryByRole('navigation')).toBeNull();
    // Nothing but the question of who it is was asked.
    expect(fetchMock.mock.calls.map((c) => c[0])).toEqual(['api/v1/auth/session']);
  });

  it('takes the page in after a login, and says who is signed in', async () => {
    const who: Who = { current: null };
    withLogin(who);
    render(<App />);
    await settle();
    type('User', 'ana');
    type('Password', 'ana-password');
    await submit();
    await settle();
    expect(screen.queryByRole('form')).toBeNull();
    expect(screen.getByRole('heading', { name: 'Real-time side' })).toBeTruthy();
    expect(screen.getByText('ana (operator)')).toBeTruthy();
  });

  it('sends what was typed, once, and does not keep the password in the page', async () => {
    const who: Who = { current: null };
    const fetchMock = withLogin(who);
    render(<App />);
    await settle();
    type('User', 'ana');
    type('Password', 'ana-password');
    await submit();
    const posts = fetchMock.mock.calls.filter((c) => c[0] === 'api/v1/auth/login');
    expect(posts).toHaveLength(1);
    expect(JSON.parse(String((posts[0]?.[1] as RequestInit).body))).toEqual({ user: 'ana', password: 'ana-password' });
    expect(document.body.innerHTML).not.toContain('ana-password');
  });

  it('says a wrong password is wrong, clears it, and does not say which part was', async () => {
    const who: Who = { current: null };
    withLogin(who, { 'auth/login': () => apiError(401, 'invalid_credentials', 'the user or the password is wrong') });
    render(<App />);
    await settle();
    type('User', 'ana');
    type('Password', 'nope');
    await submit();
    expect(screen.getByRole('alert').textContent).toBe('Wrong user or password.');
    expect((screen.getByLabelText('Password') as HTMLInputElement).value).toBe('');
    expect(screen.getByRole('form', { name: 'Sign in' })).toBeTruthy();
  });

  it('says how long to wait when the daemon is refusing a client for a time', async () => {
    const who: Who = { current: null };
    withLogin(who, {
      'auth/login': () => new Response(JSON.stringify({ error: { code: 'too_many_attempts', message: 'x' } }), { status: 429, headers: { 'Retry-After': '8' } }),
    });
    render(<App />);
    await settle();
    type('User', 'ana');
    type('Password', 'nope');
    await submit();
    expect(screen.getByRole('alert').textContent).toBe('Too many failed attempts. Try again in 8 s.');
  });

  it('goes back to the form, and says why, when a request of the page is answered 401', async () => {
    const who: Who = { current: SIGNED_IN() };
    withLogin(who);
    render(<App />);
    await settle();
    await settle();
    expect(screen.getByRole('heading', { name: 'Real-time side' })).toBeTruthy();

    who.current = null; // the session ended on the daemon
    await advance(1000); // the next poll of the status is answered 401
    expect(screen.getByRole('form', { name: 'Sign in' })).toBeTruthy();
    expect(screen.getByRole('status').textContent).toBe('Your session has ended. Sign in again.');
  });

  it('finds out that the session ended by itself, once a minute, even if the view asks little', async () => {
    const who: Who = { current: SIGNED_IN() };
    withLogin(who);
    window.location.hash = '#/system'; // a view that asks every ten seconds
    render(<App />);
    await settle();
    await settle();
    who.current = null;
    await advance(CHECK_EVERY_MS + 100);
    expect(screen.getByRole('form', { name: 'Sign in' })).toBeTruthy();
  });

  it('signs out: the daemon is told, and the form is back', async () => {
    const who: Who = { current: SIGNED_IN() };
    const fetchMock = withLogin(who);
    render(<App />);
    await settle();
    await settle();
    await signOut();
    expect(fetchMock.mock.calls.some((c) => c[0] === 'api/v1/auth/logout')).toBe(true);
    expect(screen.getByRole('form', { name: 'Sign in' })).toBeTruthy();
    expect(screen.queryByRole('status')).toBeNull(); // leaving is not a session that ended
  });

  it('lets the next person in after a sign out', async () => {
    const who: Who = { current: SIGNED_IN() };
    withLogin(who);
    render(<App />);
    await settle();
    await settle();
    await signOut();
    type('User', 'ana');
    type('Password', 'ana-password');
    await submit();
    await settle();
    expect(screen.getByText('ana (operator)')).toBeTruthy();
  });
});

describe('a daemon that does not answer the first question', () => {
  it('says so and does not show a form it is not sure is needed, and asks again by itself', async () => {
    let up = false;
    stubApi((path) => (up ? answer({}, NO_LOGIN)(path) : Promise.reject(new TypeError('failed to fetch'))));
    render(<App />);
    await settle();
    expect(screen.getByRole('alert').textContent).toContain('does not answer');
    expect(screen.queryByRole('form')).toBeNull();

    up = true;
    await advance(RETRY_EVERY_MS + 100);
    await settle();
    expect(screen.queryByRole('alert')).toBeNull();
    expect(screen.getByRole('navigation', { name: 'Views' })).toBeTruthy();
  });

  it('has a button to ask again at once', async () => {
    let up = false;
    stubApi((path) => (up ? answer({}, NO_LOGIN)(path) : Promise.reject(new TypeError('failed to fetch'))));
    render(<App />);
    await settle();
    up = true;
    await act(async () => {
      fireEvent.click(screen.getByRole('button', { name: 'Try again' }));
      await vi.advanceTimersByTimeAsync(0);
    });
    await settle();
    expect(screen.getByRole('navigation', { name: 'Views' })).toBeTruthy();
  });

  it('keeps the page of a session that was there when the daemon stops answering for a moment', async () => {
    let down = false;
    const base = answer({}, SIGNED_IN());
    stubApi((path) => (down ? Promise.reject(new TypeError('failed to fetch')) : base(path)));
    render(<App />);
    await settle();
    await settle();
    down = true;
    await advance(CHECK_EVERY_MS + 100);
    expect(screen.queryByRole('form')).toBeNull();
    expect(screen.getByRole('navigation', { name: 'Views' })).toBeTruthy();
  });
});
