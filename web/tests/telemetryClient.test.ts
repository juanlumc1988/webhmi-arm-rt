// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';

import {
  HISTORY_LENGTH,
  PAUSED_AFTER_MS,
  PING_EVERY_MS,
  PONG_WITHIN_MS,
  RETRY_BASE_MS,
  RETRY_CAP_MS,
  TelemetryConnection,
  retryDelay,
} from '../src/api/telemetryClient';
import type { TelemetrySnapshot } from '../src/api/telemetryClient';
import { onUnauthorized } from '../src/api/client';
import { FakeWebSocket, asWebSocket, frame } from './fake-websocket';

const URL = 'ws://127.0.0.1:8080/api/v1/telemetry';

let seen: TelemetrySnapshot[];
let connection: TelemetryConnection;

// A connection whose jitter is the lowest it can be (0) or the highest (0.999), as the test says.
function make(random = () => 0) {
  seen = [];
  connection = new TelemetryConnection({ url: URL, WebSocketImpl: asWebSocket, random }, (s) => seen.push(s));
  return connection;
}
const now = () => connection.snapshot();
const advance = (ms: number) => vi.advanceTimersByTimeAsync(ms);

beforeEach(() => {
  vi.useFakeTimers();
  FakeWebSocket.reset();
});
afterEach(() => {
  connection?.stop();
  vi.useRealTimers();
});

describe('the delay of coming back', () => {
  it('doubles from a second to the cap of half a minute', () => {
    const full = [1, 2, 3, 4, 5, 6, 7, 8].map((attempt) => retryDelay(attempt, true, 0));
    expect(full).toEqual([1000, 2000, 4000, 8000, 16000, 30000, 30000, 30000]);
    expect(RETRY_BASE_MS).toBe(1000);
    expect(RETRY_CAP_MS).toBe(30000);
  });

  it('is, with jitter, between half and all of it, so that pages that lost the daemon together do not come back together', () => {
    for (let attempt = 1; attempt <= 7; attempt++) {
      const raw = retryDelay(attempt, true, 0);
      expect(retryDelay(attempt, false, 0)).toBe(raw / 2);
      expect(retryDelay(attempt, false, 0.999999)).toBeGreaterThanOrEqual(Math.round(raw * 0.99));
      expect(retryDelay(attempt, false, 0.999999)).toBeLessThanOrEqual(raw);
    }
  });

  it('never goes below the first delay, nor above the cap, whatever the attempt', () => {
    expect(retryDelay(0, true, 0)).toBe(1000);
    expect(retryDelay(1000, true, 0)).toBe(30000);
    expect(retryDelay(1e9, false, 0.5)).toBeLessThanOrEqual(30000);
  });
});

describe('following the stream', () => {
  it('connects, says so, and shows what arrives: the latest frame, and the last values of each signal', () => {
    make().start();
    expect(now().phase).toBe('connecting');
    expect(FakeWebSocket.last.url).toBe(URL);
    FakeWebSocket.last.open();
    expect(now().phase).toBe('open');
    FakeWebSocket.last.receive(frame(1, [[1, 10], [2, 20]]));
    FakeWebSocket.last.receive(frame(2, [[1, 11], [2, 21]]));
    const s = now();
    expect(s.frames).toBe(2);
    expect(s.frame?.seq).toBe(2);
    expect(s.frame?.signals.map((x) => x.value)).toEqual([11, 21]);
    expect(s.history).toEqual({ 1: [10, 11], 2: [20, 21] });
    expect(s.missed).toBe(0);
    expect(s.paused).toBe(false);
  });

  it('keeps no more of each signal than a line needs', () => {
    make().start();
    FakeWebSocket.last.open();
    for (let i = 1; i <= HISTORY_LENGTH + 25; i++) {
      FakeWebSocket.last.receive(frame(i, [[1, i]]));
    }
    const values = now().history[1] ?? [];
    expect(values).toHaveLength(HISTORY_LENGTH);
    expect(values[values.length - 1]).toBe(HISTORY_LENGTH + 25);
    expect(values[0]).toBe(26);
  });

  it('counts the frames it did not get, from the jump in the numbering, and the real-time side\'s own drops', () => {
    make().start();
    FakeWebSocket.last.open();
    FakeWebSocket.last.receive(frame(5));
    FakeWebSocket.last.receive(frame(6));
    FakeWebSocket.last.receive(frame(10, [[1, 1]], { rt_dropped: 7 }));  // 7, 8 and 9 were replaced
    expect(now().missed).toBe(3);
    expect(now().rtDropped).toBe(7);
    FakeWebSocket.last.receive(frame(10));  // a number that does not advance misses nothing
    FakeWebSocket.last.receive(frame(11));
    expect(now().missed).toBe(3);
  });

  it('does not count as missed what came before it connected: the first frame has nothing before it', () => {
    make().start();
    FakeWebSocket.last.open();
    FakeWebSocket.last.receive(frame(4000));
    expect(now().missed).toBe(0);
  });

  it('ignores, and counts, what is not a message of the protocol, and carries on', () => {
    make().start();
    FakeWebSocket.last.open();
    FakeWebSocket.last.receive('hello');
    FakeWebSocket.last.receive('{"v":1,"type":"telemetry","seq":"x"}');
    FakeWebSocket.last.receive('{"v":9,"type":"telemetry"}');  // another version: ignored without a count
    FakeWebSocket.last.receive(frame(1));
    expect(now().ignored).toBe(2);
    expect(now().frames).toBe(1);
    expect(now().phase).toBe('open');
  });
});

describe('a paused stream is not a lost connection', () => {
  it('says paused after a silence of a few seconds, and not before, and clears when a frame comes', async () => {
    make().start();
    FakeWebSocket.last.open();
    FakeWebSocket.last.receive(frame(1));
    await advance(PAUSED_AFTER_MS - 1000);
    expect(now().paused).toBe(false);
    await advance(2000);
    expect(now().paused).toBe(true);
    expect(now().phase).toBe('open');
    expect(FakeWebSocket.instances).toHaveLength(1);  // it did not reconnect: nothing was lost
    FakeWebSocket.last.receive(frame(2));
    expect(now().paused).toBe(false);
  });

  it('says it too when nothing has ever arrived on an open connection', async () => {
    make().start();
    FakeWebSocket.last.open();
    await advance(PAUSED_AFTER_MS + 1000);
    expect(now().paused).toBe(true);
    expect(now().frame).toBeNull();
  });

  it('counts a pong as life: a quiet stream with an answering connection is paused, not stalled', async () => {
    make().start();
    FakeWebSocket.last.open();
    await advance(PING_EVERY_MS);
    const ping = JSON.parse(FakeWebSocket.last.sent[0] ?? '{}') as { id: string; type: string; v: number };
    expect(ping).toMatchObject({ v: 1, type: 'ping' });
    await advance(40);
    FakeWebSocket.last.receive(JSON.stringify({ v: 1, type: 'pong', id: ping.id }));
    expect(now().rttMs).toBe(40);
    await advance(PONG_WITHIN_MS + 1000);
    expect(FakeWebSocket.instances).toHaveLength(1);
    expect(now().phase).toBe('open');
  });
});

describe('a connection that does not answer is replaced', () => {
  it('no pong within the time: it lets go of the socket and connects again, with the first delay', async () => {
    make().start();
    const first = FakeWebSocket.last;
    first.open();
    await advance(PING_EVERY_MS);
    expect(first.sent).toHaveLength(1);
    await advance(PONG_WITHIN_MS);
    expect(now().phase).toBe('retrying');
    expect(first.closedWith).toBe(1000);
    // A late word from the socket that was let go of means nothing.
    first.receive(frame(1));
    expect(now().frames).toBe(0);
    await advance(RETRY_BASE_MS);
    expect(FakeWebSocket.instances).toHaveLength(2);
    expect(now().phase).toBe('connecting');
  });

  it('a pong for an older ping does not stand for the one that was asked', async () => {
    make().start();
    FakeWebSocket.last.open();
    await advance(PING_EVERY_MS);
    FakeWebSocket.last.receive('{"v":1,"type":"pong","id":"999"}');
    await advance(PONG_WITHIN_MS);
    expect(now().phase).toBe('retrying');
  });
});

describe('coming back when the connection ends', () => {
  it('waits, with a delay that grows while nothing is received, and connects again', async () => {
    make().start();
    const delays: number[] = [];
    for (let round = 0; round < 4; round++) {
      const socket = FakeWebSocket.last;
      socket.open();
      socket.end(1006);
      const s = now();
      expect(s.phase).toBe('retrying');
      delays.push((s.retryAt ?? 0) - Date.now());
      await advance(delays[delays.length - 1] ?? 0);
      expect(FakeWebSocket.instances).toHaveLength(round + 2);
    }
    // random() is 0, the lowest jitter: half of 1, 2, 4 and 8 seconds.
    expect(delays).toEqual([500, 1000, 2000, 4000]);
  });

  it('starts again from the shortest delay once a connection has delivered', async () => {
    make().start();
    for (let round = 0; round < 3; round++) {
      FakeWebSocket.last.open();
      FakeWebSocket.last.end(1006);
      await advance(60_000);
    }
    expect(now().attempt).toBe(3);
    FakeWebSocket.last.open();
    FakeWebSocket.last.receive(frame(1));
    expect(now().attempt).toBe(0);
    FakeWebSocket.last.end(1006);
    expect((now().retryAt ?? 0) - Date.now()).toBe(500);
  });

  it('takes the whole delay, none of it off for luck, after "try again later"', () => {
    make(() => 0).start();
    FakeWebSocket.last.open();
    FakeWebSocket.last.receive(frame(1));
    FakeWebSocket.last.end(1013);
    expect((now().retryAt ?? 0) - Date.now()).toBe(1000);
  });

  it('takes the whole delay too when the connection never opened: the daemon may be full, or not there', async () => {
    make(() => 0).start();
    FakeWebSocket.last.end(1006);  // the upgrade was refused: the browser says only that
    expect((now().retryAt ?? 0) - Date.now()).toBe(1000);
    await advance(1000);
    FakeWebSocket.last.end(1006);
    expect((now().retryAt ?? 0) - Date.now()).toBe(2000);
  });

  it('is about the jitter being used when the connection did open', () => {
    make(() => 0.999).start();
    FakeWebSocket.last.open();
    FakeWebSocket.last.end(1006);
    expect((now().retryAt ?? 0) - Date.now()).toBe(1000);  // half to all: here nearly all
    make(() => 0).start();
    FakeWebSocket.last.open();
    FakeWebSocket.last.end(1006);
    expect((now().retryAt ?? 0) - Date.now()).toBe(500);
  });

  it('keeps showing the last values while it waits', () => {
    make().start();
    FakeWebSocket.last.open();
    FakeWebSocket.last.receive(frame(3, [[1, 77]]));
    FakeWebSocket.last.end(1006);
    expect(now().phase).toBe('retrying');
    expect(now().frame?.signals[0]?.value).toBe(77);
  });
});

describe('when trying again is no use', () => {
  it('a close of 1008 or 1007 ends the attempts, and says so', async () => {
    for (const code of [1008, 1007]) {
      make().start();
      FakeWebSocket.last.open();
      FakeWebSocket.last.end(code);
      expect(now().phase, String(code)).toBe('failed');
      expect(now().failure).toContain(String(code));
      const before = FakeWebSocket.instances.length;
      await advance(120_000);
      expect(FakeWebSocket.instances.length).toBe(before);
      connection.stop();
    }
  });

  it('a close of 1008 is also a session that ended, and the page is told so; 1007 is not', () => {
    const heard = vi.fn();
    const off = onUnauthorized(heard);
    make().start();
    FakeWebSocket.last.open();
    FakeWebSocket.last.end(1007);
    expect(heard).not.toHaveBeenCalled();
    connection.stop();
    make().start();
    FakeWebSocket.last.open();
    FakeWebSocket.last.end(1008);
    expect(heard).toHaveBeenCalledTimes(1);
    off();
  });

  it('an error that says the daemon does not speak this protocol is told as it was, and ends the attempts', async () => {
    make().start();
    FakeWebSocket.last.open();
    FakeWebSocket.last.receive('{"v":1,"type":"error","code":"unsupported_version","message":"this server speaks version 1"}');
    expect(now().failure).toBe('unsupported_version: this server speaks version 1');
    FakeWebSocket.last.end(1005);  // whatever the close says
    expect(now().phase).toBe('failed');
    expect(now().failure).toBe('unsupported_version: this server speaks version 1');
  });

  it('an error about one message (an unknown type) does not end anything', async () => {
    make().start();
    FakeWebSocket.last.open();
    FakeWebSocket.last.receive('{"v":1,"type":"error","code":"unknown_type","message":"the only message a client sends is ping"}');
    FakeWebSocket.last.end(1006);
    expect(now().phase).toBe('retrying');
  });

  it('an internal error of the daemon (1011) is tried again', () => {
    make().start();
    FakeWebSocket.last.open();
    FakeWebSocket.last.end(1011);
    expect(now().phase).toBe('retrying');
  });

  it('an address the browser will not open is a failure and not a loop', async () => {
    FakeWebSocket.failWith = new DOMException('insecure', 'SecurityError');
    make().start();
    expect(now().phase).toBe('failed');
    expect(now().failure).toContain('insecure');
    await advance(120_000);
    expect(FakeWebSocket.instances).toHaveLength(0);
  });
});

describe('starting and stopping', () => {
  it('stop() closes the socket, cancels what was waiting and does not come back', async () => {
    make().start();
    FakeWebSocket.last.open();
    FakeWebSocket.last.end(1006);
    connection.stop();
    expect(now().phase).toBe('stopped');
    await advance(120_000);
    expect(FakeWebSocket.instances).toHaveLength(1);

    make().start();
    const socket = FakeWebSocket.last;
    socket.open();
    connection.stop();
    expect(socket.closedWith).toBe(1000);
    socket.receive(frame(1));  // a word from a socket that was let go of
    expect(now().frames).toBe(0);
    await advance(120_000);
    expect(socket.sent).toHaveLength(0);
  });

  it('can be started again, and starting twice is one connection', () => {
    make().start();
    connection.start();
    expect(FakeWebSocket.instances).toHaveLength(1);
    connection.stop();
    connection.start();
    expect(FakeWebSocket.instances).toHaveLength(2);
    expect(now().phase).toBe('connecting');
    expect(now().attempt).toBe(0);
  });

  it('keeps what was received while it was stopped, for the view to show', () => {
    make().start();
    FakeWebSocket.last.open();
    FakeWebSocket.last.receive(frame(1, [[1, 5]]));
    connection.stop();
    expect(now().frame?.signals[0]?.value).toBe(5);
    expect(now().frames).toBe(1);
  });

  it('tells the listener of every change', () => {
    make().start();
    const phases = () => seen.map((s) => s.phase);
    FakeWebSocket.last.open();
    FakeWebSocket.last.receive(frame(1));
    expect(phases()[0]).toBe('connecting');
    expect(phases()).toContain('open');
    expect(seen.length).toBeGreaterThanOrEqual(3);
    // What it is told is a copy: a later change does not change what the listener kept.
    const first = seen[seen.length - 1];
    FakeWebSocket.last.receive(frame(2, [[1, 9]]));
    expect(first?.history[1]).toEqual([100]);
  });
});
