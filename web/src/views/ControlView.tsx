// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { useEffect, useRef, useState } from 'preact/hooks';

import { sendCommand } from '../api/auth';
import { getStatus } from '../api/client';
import { ApiError } from '../api/types';
import type { CommandRequest, Session } from '../api/types';
import { MODES, formatCount, formatMode } from '../format';
import { usePolling } from '../hooks/usePolling';

/** How often what the controls act on is asked for. */
export const CONTROL_INTERVAL_MS = 1000;

interface Choice {
  command: CommandRequest;
  /** What is asked of the person to confirm. */
  question: string;
}

const RESET: Choice = { command: { type: 'reset_counters' }, question: 'Reset the counters of the real-time side?' };

const modeChoice = (mode: number): Choice => ({
  command: { type: 'set_mode', argument: mode },
  question: `Set the real-time side to ${formatMode(mode)}?`,
});

type Outcome = { ok: true; id: number } | { ok: false; message: string };

/** What a command that was not queued says, for the person. */
export function commandProblem(error: unknown): string {
  if (!(error instanceof ApiError)) {
    return 'The command was not sent.';
  }
  switch (error.status) {
    case 401:
      return 'Your session has ended.';
    case 403:
      return 'Your account may read, but not send commands.';
    case 503:
      return error.code === 'queue_full'
        ? 'The real-time side is not taking commands as fast as they come. Nothing was sent: try again.'
        : 'The real-time side is not running. Nothing was sent.';
    default:
      return `The command was not sent: ${error.message}`;
  }
}

/**
 * The commands, for who may give them. Each one asks first (a command moves a machine, and a
 * click is easy to make by mistake), and says what became of it: that it was queued, which is all
 * the daemon knows; what the real-time side did with it is in the counters beside.
 */
export function ControlView({ session, intervalMs = CONTROL_INTERVAL_MS }: { session: Session; intervalMs?: number }) {
  const { data, error } = usePolling((signal) => getStatus({ signal }), intervalMs);
  const [pending, setPending] = useState<Choice | null>(null);
  const [sending, setSending] = useState(false);
  const [outcome, setOutcome] = useState<Outcome | null>(null);
  const confirmRef = useRef<HTMLButtonElement | null>(null);

  const canSend = session.role === 'operator';
  const running = data?.rt.state === 'ok';

  // The question is where the keyboard goes once it is there, so that what was chosen is decided
  // from the keyboard too.
  useEffect(() => {
    if (pending !== null) {
      confirmRef.current?.focus();
    }
  }, [pending]);

  const ask = (choice: Choice) => {
    setOutcome(null);
    setPending(choice);
  };

  const confirm = async () => {
    if (pending === null) {
      return;
    }
    const { command } = pending;
    setPending(null);
    setSending(true);
    try {
      const accepted = await sendCommand(command);
      setOutcome({ ok: true, id: accepted.id });
    } catch (failure) {
      setOutcome({ ok: false, message: commandProblem(failure) });
    }
    setSending(false);
  };

  return (
    <section aria-labelledby="control-title">
      <h2 id="control-title">Control</h2>

      {!canSend && (
        <p role="status" class="banner">
          Your account can read, but not send commands.
        </p>
      )}

      {data === null ? (
        <p role="status">{error === null ? 'Asking the daemon…' : `The daemon does not answer (${error.message}).`}</p>
      ) : (
        <>
          {error !== null && (
            <p role="alert" class="banner banner-error">
              The daemon does not answer ({error.message}). These are the last values it gave.
            </p>
          )}
          {data.status !== null && (
            <dl class="values" aria-label="What the commands act on">
              <div><dt>Mode</dt><dd>{formatMode(data.status.mode)}</dd></div>
              <div><dt>Commands applied</dt><dd>{formatCount(data.status.commands_applied)}</dd></div>
              <div><dt>Commands rejected</dt><dd>{formatCount(data.status.commands_rejected)}</dd></div>
            </dl>
          )}
          {canSend && !running && (
            <p role="status" class="warning">
              The real-time side is not running: a command would not be queued.
            </p>
          )}
        </>
      )}

      {canSend && (
        <>
          <fieldset class="controls" disabled={sending || pending !== null}>
            <legend>Mode</legend>
            {MODES.map((name, mode) => (
              <button
                key={name}
                type="button"
                disabled={!running}
                aria-pressed={data?.status?.mode === mode}
                onClick={() => ask(modeChoice(mode))}
              >
                {name} ({mode})
              </button>
            ))}
          </fieldset>
          <fieldset class="controls" disabled={sending || pending !== null}>
            <legend>Counters</legend>
            <button type="button" disabled={!running} onClick={() => ask(RESET)}>
              Reset
            </button>
          </fieldset>
        </>
      )}

      {pending !== null && (
        <div role="alertdialog" aria-labelledby="confirm-question" class="banner confirm">
          <p id="confirm-question">{pending.question}</p>
          <button type="button" ref={confirmRef} onClick={() => void confirm()}>
            Confirm
          </button>{' '}
          <button type="button" onClick={() => setPending(null)}>
            Cancel
          </button>
        </div>
      )}

      {sending && <p role="status">Sending…</p>}
      {outcome?.ok === true && (
        <p role="status" class="banner">
          Queued as command {outcome.id}. The real-time side confirms it in the counters above.
        </p>
      )}
      {outcome?.ok === false && (
        <p role="alert" class="banner banner-error">
          {outcome.message}
        </p>
      )}
    </section>
  );
}
