// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { useEffect, useState } from 'preact/hooks';

import { useSession } from './hooks/useSession';
import { ControlView } from './views/ControlView';
import { LoginView } from './views/LoginView';
import { StatusView } from './views/StatusView';
import { SystemView } from './views/SystemView';
import { TelemetryView } from './views/TelemetryView';

const VIEWS = [
  { id: 'status', label: 'Status' },
  { id: 'telemetry', label: 'Telemetry' },
  { id: 'control', label: 'Control' },
  { id: 'system', label: 'System' },
] as const;

type ViewId = (typeof VIEWS)[number]['id'];

// The view is in the address (#/status), so that a reload, a bookmark and the back
// button all keep it. Anything that is not a view is the first one.
function viewFromHash(hash: string): ViewId {
  const id = hash.replace(/^#\/?/, '');
  return VIEWS.find((v) => v.id === id)?.id ?? 'status';
}

export function App() {
  const { state, signIn, signOut, retry } = useSession();
  const [view, setView] = useState<ViewId>(() => viewFromHash(window.location.hash));

  useEffect(() => {
    const onHashChange = () => setView(viewFromHash(window.location.hash));
    window.addEventListener('hashchange', onHashChange);
    return () => window.removeEventListener('hashchange', onHashChange);
  }, []);

  // Nothing of the daemon is shown to someone who is not known to it: the first thing the page
  // does is ask who it is talking to.
  if (state.phase === 'checking') {
    return <p role="status">Asking the daemon…</p>;
  }
  if (state.phase === 'unreachable') {
    return (
      <main>
        <p role="alert" class="banner banner-error">
          The daemon does not answer ({state.error.message}).
        </p>
        <button type="button" onClick={retry}>
          Try again
        </button>
      </main>
    );
  }
  if (state.phase === 'login') {
    return <LoginView notice={state.notice} onSubmit={signIn} />;
  }
  const { session } = state;

  return (
    <>
      <header>
        <h1>webhmi</h1>
        <nav aria-label="Views">
          {VIEWS.map((v) => (
            <a
              key={v.id}
              href={`#/${v.id}`}
              aria-current={v.id === view ? 'page' : undefined}
            >
              {v.label}
            </a>
          ))}
        </nav>
        {session.auth === 'password' && (
          <p class="who">
            <span>
              {session.user} ({session.role})
            </span>{' '}
            <button type="button" onClick={() => void signOut()}>
              Sign out
            </button>
          </p>
        )}
      </header>
      <main>
        {view === 'status' && <StatusView />}
        {view === 'telemetry' && <TelemetryView />}
        {view === 'control' && <ControlView session={session} />}
        {view === 'system' && <SystemView />}
      </main>
    </>
  );
}
