// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { useState } from 'preact/hooks';

import { ApiError } from '../api/types';

/** What a refused login says, in words for the person: the daemon's own say nothing they can use. */
export function loginProblem(error: unknown): string {
  if (!(error instanceof ApiError)) {
    return 'The sign-in failed.';
  }
  switch (error.status) {
    case 401:
      return 'Wrong user or password.';
    case 429:
      return error.retryAfterS === undefined
        ? 'Too many failed attempts. Try again in a moment.'
        : `Too many failed attempts. Try again in ${error.retryAfterS} s.`;
    case 503:
      return 'The device is busy checking another sign-in. Try again.';
    case 400:
    case 413:
      return 'That user or password cannot be sent.';
    default:
      return error.kind === 'http' ? error.message : `The daemon does not answer (${error.message}).`;
  }
}

interface Props {
  /** Why the form is shown again, if it is (a session that ended). */
  notice: string | null;
  onSubmit(user: string, password: string): Promise<void>;
}

export function LoginView({ notice, onSubmit }: Props) {
  const [busy, setBusy] = useState(false);
  const [problem, setProblem] = useState<string | null>(null);

  const submit = async (event: Event) => {
    event.preventDefault();
    const form = event.currentTarget as HTMLFormElement;
    const data = new FormData(form);
    const user = String(data.get('user') ?? '');
    const password = String(data.get('password') ?? '');
    setBusy(true);
    setProblem(null);
    try {
      await onSubmit(user, password);
    } catch (error) {
      // The password is not kept: what was typed is cleared, and the user is left to correct.
      form.reset();
      setProblem(loginProblem(error));
      setBusy(false);
    }
  };

  return (
    <main class="login">
      <h1>webhmi</h1>
      <h2 id="login-title">Sign in</h2>
      {notice !== null && <p role="status" class="banner">{notice}</p>}
      <form aria-labelledby="login-title" onSubmit={(e) => void submit(e)}>
        <label>
          User
          <input name="user" type="text" autocomplete="username" required maxLength={64} disabled={busy} />
        </label>
        <label>
          Password
          <input name="password" type="password" autocomplete="current-password" required maxLength={256} disabled={busy} />
        </label>
        <button type="submit" disabled={busy}>
          {busy ? 'Signing in…' : 'Sign in'}
        </button>
        {problem !== null && <p role="alert" class="banner banner-error">{problem}</p>}
      </form>
    </main>
  );
}
