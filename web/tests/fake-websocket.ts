// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

// Test support: a WebSocket that does what the test says, when it says it. The real one opens, hears,
// and closes in its own time; this one does it on command, so that a test can put the connection in
// any state and look at what the page does about it.

export class FakeWebSocket {
  static instances: FakeWebSocket[] = [];

  /** A constructor that throws, as the browser's does for an address it will not open. */
  static failWith: Error | undefined;

  static reset(): void {
    FakeWebSocket.instances = [];
    FakeWebSocket.failWith = undefined;
  }

  static get last(): FakeWebSocket {
    const socket = FakeWebSocket.instances[FakeWebSocket.instances.length - 1];
    if (socket === undefined) {
      throw new Error('no WebSocket was made');
    }
    return socket;
  }

  readyState = 0; // CONNECTING
  readonly sent: string[] = [];
  closedWith: number | undefined;
  onopen: ((event: Event) => void) | null = null;
  onmessage: ((event: MessageEvent) => void) | null = null;
  onclose: ((event: CloseEvent) => void) | null = null;
  onerror: ((event: Event) => void) | null = null;

  constructor(readonly url: string) {
    if (FakeWebSocket.failWith !== undefined) {
      throw FakeWebSocket.failWith;
    }
    FakeWebSocket.instances.push(this);
  }

  send(data: string): void {
    if (this.readyState !== 1) {
      throw new DOMException('not open', 'InvalidStateError');
    }
    this.sent.push(data);
  }

  /** What the page does: starts to close. */
  close(code = 1000): void {
    this.closedWith = code;
    this.readyState = 2;
  }

  // ---- what the network and the daemon do

  open(): void {
    this.readyState = 1;
    this.onopen?.(new Event('open'));
  }

  receive(text: string): void {
    this.onmessage?.(new MessageEvent('message', { data: text }));
  }

  /** The connection ends, as the daemon or the network ended it. */
  end(code = 1006): void {
    this.readyState = 3;
    this.onclose?.(new CloseEvent('close', { code }));
  }
}

export const asWebSocket = FakeWebSocket as unknown as typeof WebSocket;

/** A frame as the daemon builds it, with the signals given as [id, value]. */
export function frame(seq: number, signals: Array<[number, number]> = [[1, 100]], extra: Record<string, unknown> = {}): string {
  return JSON.stringify({
    v: 1,
    type: 'telemetry',
    seq,
    ts_ns: 1_000_000 * seq,
    rt_dropped: 0,
    coalesced: 0,
    signals: signals.map(([id, value]) => ({ id, value, seq: seq * 10, ts_ns: 1_000_000 * seq, flags: 0 })),
    ...extra,
  });
}
