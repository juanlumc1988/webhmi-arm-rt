import { useEffect, useState } from 'preact/hooks';

type Reach = 'checking' | 'reachable' | 'unreachable';

// The scaffold: it asks the daemon whether it is there. The views replace this.
export function App() {
  const [reach, setReach] = useState<Reach>('checking');

  useEffect(() => {
    const abort = new AbortController();
    fetch('api/v1/health', { signal: abort.signal, cache: 'no-store' })
      .then((response) => setReach(response.ok ? 'reachable' : 'unreachable'))
      .catch(() => {
        if (!abort.signal.aborted) {
          setReach('unreachable');
        }
      });
    return () => abort.abort();
  }, []);

  return (
    <main>
      <h1>webhmi</h1>
      <p role="status">
        {reach === 'checking' && 'Looking for the daemon…'}
        {reach === 'reachable' && 'The daemon answers.'}
        {reach === 'unreachable' && 'The daemon does not answer.'}
      </p>
    </main>
  );
}
