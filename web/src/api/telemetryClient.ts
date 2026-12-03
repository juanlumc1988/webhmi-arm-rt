// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

// The connection of the page to the telemetry WebSocket (docs/api/telemetry-websocket.md): it
// connects, follows what arrives, and, when the connection ends, comes back, as the document asks
// of a client:
//
//   - **with a growing delay**: a second, doubling to thirty, with some randomness, so that a
//     restarted daemon is not met by every page at once; and the whole delay, with none taken off
//     for luck, after a close of 1013 ("try again later") or an upgrade that was refused (the
//     browser does not say why, only that the connection never opened);
//   - **telling a paused stream from a lost connection**: no message is sent when the real-time
//     side produces nothing, so silence is "paused" and not an error; but a connection that does not
//     answer a ping is stalled, and is replaced;
//   - **not for ever when it is no use**: a close of 1007 or 1008, or an error that says the daemon
//     does not speak this protocol, ends the attempts, and says so.
//
// It keeps what a page needs to show: the latest frame, a short history of each signal, and how
// many frames arrived, were missed (the jump in `seq`) and were dropped by the real-time side.

import { notifyUnauthorized } from './client';
import { parseServerMessage, pingMessage } from './telemetry';
import type { TelemetryFrame } from './telemetry';

export type Phase = 'connecting' | 'open' | 'retrying' | 'failed' | 'stopped';

export interface TelemetrySnapshot {
  phase: Phase;
  /** Consecutive attempts that did not get a frame: what the next delay grows with. */
  attempt: number;
  /** When the next attempt is made (milliseconds, on the clock of Date.now), while retrying. */
  retryAt: number | null;
  /** The latest frame, and when it arrived. */
  frame: TelemetryFrame | null;
  frameAt: number | null;
  /** Open, and no message for longer than PAUSED_AFTER_MS. */
  paused: boolean;
  /** Messages received on this page, of every connection. */
  frames: number;
  /** Frames the server built that this connection did not get: the jumps in `seq`. */
  missed: number;
  /** The real-time side's own count of events it could not queue, as of the latest frame. */
  rtDropped: number | null;
  /** The round trip of the last ping. */
  rttMs: number | null;
  /** Messages that were not what the document says, and were ignored. */
  ignored: number;
  /** Why it is failed, or what the daemon last said was wrong. */
  failure: string | null;
  /** The last values of each signal, oldest first. */
  history: Record<number, number[]>;
}

export const INITIAL_SNAPSHOT: TelemetrySnapshot = {
  phase: 'stopped',
  attempt: 0,
  retryAt: null,
  frame: null,
  frameAt: null,
  paused: false,
  frames: 0,
  missed: 0,
  rtDropped: null,
  rttMs: null,
  ignored: 0,
  failure: null,
  history: {},
};

/** The delays of reconnecting, and what is judged a stall: exported so that the tests use them. */
export const RETRY_BASE_MS = 1000;
export const RETRY_CAP_MS = 30_000;
export const PAUSED_AFTER_MS = 3000;
export const PING_EVERY_MS = 15_000;
export const PONG_WITHIN_MS = 5000;
export const HISTORY_LENGTH = 60;

/** Close codes after which trying again is no use: the daemon refused what this page says. */
const POLICY_CLOSE = 1008;
const FATAL_CLOSES = new Set([1007, POLICY_CLOSE]);
/** Errors the daemon says about a message this page sent, after which it closes. */
const FATAL_ERRORS = new Set(['bad_json', 'bad_message', 'unsupported_version']);
const TRY_AGAIN_LATER = 1013;

export interface Options {
  url: string;
  /** The WebSocket class: the browser's, or a fake. */
  WebSocketImpl?: typeof WebSocket;
  /** A number in [0, 1), for the jitter of the delay. */
  random?: () => number;
}

export type Listener = (snapshot: TelemetrySnapshot) => void;

/**
 * The delay before attempt number `attempt` (1 for the first retry). Doubles from
 * RETRY_BASE_MS to RETRY_CAP_MS. With `full`, all of it; otherwise between half and all, so that
 * pages that lost the daemon together do not come back together.
 */
export function retryDelay(attempt: number, full: boolean, random: number): number {
  const raw = Math.min(RETRY_CAP_MS, RETRY_BASE_MS * 2 ** Math.max(0, attempt - 1));
  return full ? raw : Math.round(raw * (0.5 + 0.5 * random));
}

export class TelemetryConnection {
  private readonly url: string;
  private readonly Impl: typeof WebSocket;
  private readonly random: () => number;
  private readonly listener: Listener;

  private state: TelemetrySnapshot = { ...INITIAL_SNAPSHOT };
  private socket: WebSocket | null = null;
  private running = false;
  private opened = false;
  private gotFrame = false;
  private lastSeq: number | null = null;
  private lastActivity = 0;
  private fatal = false;
  private pingCounter = 0;
  private outstanding: { id: string; sentAt: number } | null = null;
  private retryTimer: ReturnType<typeof setTimeout> | undefined;
  private pingTimer: ReturnType<typeof setTimeout> | undefined;
  private pongTimer: ReturnType<typeof setTimeout> | undefined;
  private pauseTimer: ReturnType<typeof setInterval> | undefined;
  private history = new Map<number, number[]>();

  constructor(options: Options, listener: Listener) {
    this.url = options.url;
    this.Impl = options.WebSocketImpl ?? WebSocket;
    this.random = options.random ?? Math.random;
    this.listener = listener;
  }

  snapshot(): TelemetrySnapshot {
    const history: Record<number, number[]> = {};
    for (const [id, values] of this.history) {
      history[id] = [...values];
    }
    return { ...this.state, history };
  }

  /** Connects, and goes on connecting until stop(). Does nothing if it is running. */
  start(): void {
    if (this.running) {
      return;
    }
    this.running = true;
    this.fatal = false;
    this.state = { ...this.state, attempt: 0, failure: null };
    this.connect();
  }

  /** Closes the connection and stops trying. What was received is kept. */
  stop(): void {
    this.running = false;
    this.clearTimers();
    this.abandon();
    this.set({ phase: 'stopped', retryAt: null, paused: false });
  }

  private set(change: Partial<TelemetrySnapshot>): void {
    this.state = { ...this.state, ...change };
    this.listener(this.snapshot());
  }

  private connect(): void {
    this.opened = false;
    this.gotFrame = false;
    this.lastSeq = null;
    this.outstanding = null;
    this.set({ phase: 'connecting', retryAt: null, paused: false });
    let socket: WebSocket;
    try {
      socket = new this.Impl(this.url);
    } catch (error) {
      // An address the browser will not open: no use trying again.
      this.running = false;
      this.set({ phase: 'failed', failure: error instanceof Error ? error.message : String(error) });
      return;
    }
    this.socket = socket;
    socket.onopen = () => this.onOpen(socket);
    socket.onmessage = (event) => this.onMessage(socket, event);
    socket.onclose = (event) => this.onClose(socket, event.code);
    // An error is always followed by a close, which is where it is dealt with.
    socket.onerror = () => undefined;
  }

  private onOpen(socket: WebSocket): void {
    if (socket !== this.socket) {
      return;
    }
    this.opened = true;
    this.lastActivity = Date.now();
    this.set({ phase: 'open', paused: false });
    this.pauseTimer = setInterval(() => this.checkPause(), 1000);
    this.schedulePing();
  }

  private onMessage(socket: WebSocket, event: MessageEvent): void {
    if (socket !== this.socket || typeof event.data !== 'string') {
      return;
    }
    const message = parseServerMessage(event.data);
    if (message === null) {
      this.set({ ignored: this.state.ignored + 1 });
      return;
    }
    this.lastActivity = Date.now();
    switch (message.kind) {
      case 'telemetry':
        this.onFrame(message.frame);
        break;
      case 'pong':
        this.onPong(message.id);
        break;
      case 'error':
        if (FATAL_ERRORS.has(message.code)) {
          this.fatal = true;
        }
        this.set({ failure: `${message.code}: ${message.message}` });
        break;
      case 'unknown':
        break;
    }
  }

  private onFrame(frame: TelemetryFrame): void {
    // The jump in the numbering is what this connection did not get (the server replaces the frames
    // a client is too slow to take). The first frame of a connection has nothing before it.
    const missed =
      this.lastSeq !== null && frame.seq > this.lastSeq + 1 ? frame.seq - this.lastSeq - 1 : 0;
    this.lastSeq = frame.seq;
    for (const signal of frame.signals) {
      const values = this.history.get(signal.id) ?? [];
      values.push(signal.value);
      if (values.length > HISTORY_LENGTH) {
        values.shift();
      }
      this.history.set(signal.id, values);
    }
    const healthy = !this.gotFrame;
    this.gotFrame = true;
    this.set({
      frame,
      frameAt: Date.now(),
      paused: false,
      frames: this.state.frames + 1,
      missed: this.state.missed + missed,
      rtDropped: frame.rt_dropped,
      // A connection that delivers is a connection that works: the next loss starts from the
      // shortest delay again.
      attempt: healthy ? 0 : this.state.attempt,
    });
  }

  private onPong(id: string | number | null): void {
    const out = this.outstanding;
    if (out === null || String(id) !== out.id) {
      return;
    }
    this.outstanding = null;
    clearTimeout(this.pongTimer);
    this.set({ rttMs: Date.now() - out.sentAt });
  }

  private checkPause(): void {
    if (!this.state.paused && Date.now() - this.lastActivity > PAUSED_AFTER_MS) {
      this.set({ paused: true });
    }
  }

  private schedulePing(): void {
    this.pingTimer = setTimeout(() => {
      const socket = this.socket;
      if (socket === null || socket.readyState !== 1) {
        return;
      }
      const id = String(++this.pingCounter);
      this.outstanding = { id, sentAt: Date.now() };
      try {
        socket.send(pingMessage(id));
      } catch {
        return; // it is closing: the close says so
      }
      // No answer: the connection is stalled (a cable pulled, a daemon that hangs), and the
      // kernel would take half a minute to say so. Replace it.
      this.pongTimer = setTimeout(() => {
        if (socket === this.socket) {
          this.lose(1006, false);
        }
      }, PONG_WITHIN_MS);
      this.schedulePing();
    }, PING_EVERY_MS);
  }

  private onClose(socket: WebSocket, code: number): void {
    if (socket !== this.socket) {
      return;
    }
    this.lose(code, true);
  }

  /** The connection is over, because it ended or because it is replaced. */
  private lose(code: number, ended: boolean): void {
    this.clearTimers();
    if (!ended) {
      this.abandon();
    }
    this.socket = null;
    if (!this.running) {
      return;
    }
    if (this.fatal || FATAL_CLOSES.has(code)) {
      this.running = false;
      if (code === POLICY_CLOSE) {
        // The daemon ends a WebSocket with its session (1008): the page asks whether it has one.
        notifyUnauthorized();
      }
      this.set({
        phase: 'failed',
        retryAt: null,
        paused: false,
        failure: this.state.failure ?? `the daemon closed the connection (${code}) and will not take this page`,
      });
      return;
    }
    const attempt = this.state.attempt + 1;
    // The whole delay after "try again later", and after an upgrade that was refused: the browser
    // does not say why a connection never opened, and the usual reason is that the daemon is full.
    const full = code === TRY_AGAIN_LATER || !this.opened;
    const delay = retryDelay(attempt, full, this.random());
    const retryAt = Date.now() + delay;
    this.set({ phase: 'retrying', attempt, retryAt, paused: false });
    this.retryTimer = setTimeout(() => {
      if (this.running) {
        this.connect();
      }
    }, delay);
  }

  /** Lets go of the socket without waiting for it: its events no longer count. */
  private abandon(): void {
    const socket = this.socket;
    this.socket = null;
    if (socket === null) {
      return;
    }
    socket.onopen = null;
    socket.onmessage = null;
    socket.onclose = null;
    socket.onerror = null;
    try {
      socket.close(1000);
    } catch {
      // already closed
    }
  }

  private clearTimers(): void {
    clearTimeout(this.retryTimer);
    clearTimeout(this.pingTimer);
    clearTimeout(this.pongTimer);
    clearInterval(this.pauseTimer);
  }
}
