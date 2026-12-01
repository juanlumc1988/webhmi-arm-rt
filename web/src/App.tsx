// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { useEffect, useState } from 'preact/hooks';

import { StatusView } from './views/StatusView';
import { SystemView } from './views/SystemView';
import { TelemetryView } from './views/TelemetryView';

const VIEWS = [
  { id: 'status', label: 'Status' },
  { id: 'telemetry', label: 'Telemetry' },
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
  const [view, setView] = useState<ViewId>(() => viewFromHash(window.location.hash));

  useEffect(() => {
    const onHashChange = () => setView(viewFromHash(window.location.hash));
    window.addEventListener('hashchange', onHashChange);
    return () => window.removeEventListener('hashchange', onHashChange);
  }, []);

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
      </header>
      <main>
        {view === 'status' && <StatusView />}
        {view === 'telemetry' && <TelemetryView />}
        {view === 'system' && <SystemView />}
      </main>
    </>
  );
}
