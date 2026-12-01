import { cleanup, render, screen, waitFor } from '@testing-library/preact';
import { afterEach, describe, expect, it, vi } from 'vitest';

import { App } from '../src/App';

afterEach(() => {
  cleanup();
  vi.unstubAllGlobals();
});

describe('the scaffold', () => {
  it('says the daemon answers when /api/v1/health does', async () => {
    vi.stubGlobal('fetch', vi.fn(async () => new Response('{"status":"ok"}', { status: 200 })));
    render(<App />);
    await waitFor(() => expect(screen.getByRole('status').textContent).toBe('The daemon answers.'));
  });

  it('says it does not when the request fails or is refused', async () => {
    vi.stubGlobal('fetch', vi.fn(async () => Promise.reject(new TypeError('network'))));
    const { unmount } = render(<App />);
    await waitFor(() => expect(screen.getByRole('status').textContent).toBe('The daemon does not answer.'));
    unmount();

    vi.stubGlobal('fetch', vi.fn(async () => new Response('{}', { status: 503 })));
    render(<App />);
    await waitFor(() => expect(screen.getByRole('status').textContent).toBe('The daemon does not answer.'));
  });
});
