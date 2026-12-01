// @vitest-environment node
// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

// The mock's telemetry WebSocket, over a real socket and with the WebSocket client of Node, held
// to the document the daemon is held to (docs/api/telemetry-websocket.json): what the page is
// developed against is what the daemon sends.

import { afterEach, beforeEach, describe, expect, it } from 'vitest';

import { TELEMETRY_HZ, TELEMETRY_PATH, createMock, telemetryFrame } from '../mock/server.mjs';
import type { Mock } from '../mock/server.mjs';
import { problems, telemetryDocument, telemetrySchema, unsupportedKeywords } from './contract';

let mock: Mock;
let port: number;
const sockets: WebSocket[] = [];

beforeEach(async () => {
  mock = createMock({ scenario: 'ok' });
  port = await mock.listen(0);
});
afterEach(async () => {
  for (const socket of sockets.splice(0)) {
    socket.close();
  }
  await mock.close();
});

/** A client, with the messages it gets kept and awaited. */
function client(path = TELEMETRY_PATH) {
  const socket = new WebSocket(`ws://127.0.0.1:${port}${path}`);
  sockets.push(socket);
  const messages: string[] = [];
  const waiting: Array<() => void> = [];
  let closeCode: number | undefined;
  let opened = false;
  let failed = false;
  socket.addEventListener('open', () => { opened = true; });
  // A handshake that is refused is an error and, in Node's client, nothing more.
  socket.addEventListener('error', () => {
    failed = true;
    waiting.splice(0).forEach((resume) => resume());
  });
  socket.addEventListener('message', (event) => {
    messages.push(String(event.data));
    waiting.splice(0).forEach((resume) => resume());
  });
  socket.addEventListener('close', (event) => {
    closeCode = event.code;
    waiting.splice(0).forEach((resume) => resume());
  });
  const until = async (condition: () => boolean, ms = 3000) => {
    const deadline = Date.now() + ms;
    while (!condition()) {
      if (Date.now() > deadline) {
        return false;
      }
      await new Promise<void>((resume) => {
        waiting.push(resume);
        setTimeout(resume, 20);
      });
    }
    return true;
  };
  return { socket, messages, until, opened: () => opened, closeCode: () => closeCode, failed: () => failed };
}

describe('the mock\'s telemetry WebSocket', () => {
  it('sends frames at the rate of the daemon\'s profile, each as the document says', async () => {
    const c = client();
    expect(await c.until(() => c.messages.length >= 5)).toBe(true);
    const validate = telemetrySchema('TelemetryFrame');
    let last = 0;
    for (const text of c.messages) {
      const frame = JSON.parse(text) as { seq: number };
      expect(problems(validate, frame), text).toEqual([]);
      expect(frame.seq).toBeGreaterThan(last);
      last = frame.seq;
    }
    expect(TELEMETRY_HZ).toBe(10);
  });

  it('answers a ping with a pong that carries the id, as the document says', async () => {
    const c = client();
    expect(await c.until(() => c.opened())).toBe(true);
    c.socket.send(JSON.stringify({ v: 1, type: 'ping', id: 'abc' }));
    expect(await c.until(() => c.messages.some((m) => m.includes('"pong"')))).toBe(true);
    const pong = JSON.parse(c.messages.find((m) => m.includes('"pong"')) ?? '{}') as unknown;
    expect(pong).toEqual({ id: 'abc', type: 'pong', v: 1 });
    expect(problems(telemetrySchema('Pong'), pong)).toEqual([]);
  });

  it('refuses what it does not take, with an error as the document says, and closes', async () => {
    const c = client();
    expect(await c.until(() => c.opened())).toBe(true);
    c.socket.send('hello');
    expect(await c.until(() => c.closeCode() !== undefined)).toBe(true);
    expect(c.closeCode()).toBe(1008);
    const error = JSON.parse(c.messages.find((m) => m.includes('"error"')) ?? '{}') as unknown;
    expect(problems(telemetrySchema('Error'), error)).toEqual([]);
  });

  it('sends none while the real-time side is not running, and the connection stays: that is a paused stream', async () => {
    const c = client();
    expect(await c.until(() => c.messages.length >= 1)).toBe(true);
    mock.setScenario('stale');
    await new Promise((resume) => setTimeout(resume, 300));  // frames in flight arrive
    const seen = c.messages.length;
    await new Promise((resume) => setTimeout(resume, 500));
    expect(c.messages.length).toBe(seen);
    expect(c.closeCode()).toBeUndefined();
    mock.setScenario('ok');
    expect(await c.until(() => c.messages.length > seen)).toBe(true);
  });

  it('is not a WebSocket anywhere else', async () => {
    const c = client('/api/v1/status');
    expect(await c.until(() => c.failed() || c.closeCode() !== undefined)).toBe(true);
    expect(c.opened()).toBe(false);
    expect(mock.clients).toBe(0);
  });

  it('counts its clients, and ends them when it is closed', async () => {
    const a = client();
    const b = client();
    expect(await a.until(() => a.opened() && b.opened())).toBe(true);
    expect(mock.clients).toBe(2);
    await mock.close();
    expect(await a.until(() => a.closeCode() !== undefined)).toBe(true);
    expect(await a.until(() => mock.clients === 0)).toBe(true);
  });
});

describe('the document of the messages', () => {
  it('uses only keywords the checkers understand, so that it cannot say more than is checked', () => {
    for (const [name, schema] of Object.entries(telemetryDocument.components.schemas)) {
      expect(unsupportedKeywords(schema), name).toEqual([]);
    }
  });

  it('has an example for every message, and each is valid against its own schema', () => {
    for (const [name, schema] of Object.entries(telemetryDocument.components.schemas)) {
      expect(schema.example, `${name} has an example`).toBeDefined();
      expect(problems(telemetrySchema(name), schema.example), name).toEqual([]);
    }
  });

  it('refuses a frame that is not what it says (an extra field, a missing one, a wrong kind)', () => {
    const validate = telemetrySchema('TelemetryFrame');
    const good = telemetryFrame(1, 1000);
    expect(problems(validate, good)).toEqual([]);
    expect(problems(validate, { ...good, new: 1 })).not.toEqual([]);
    const { coalesced: _removed, ...without } = good;
    expect(problems(validate, without)).not.toEqual([]);
    expect(problems(validate, { ...good, seq: '1' })).not.toEqual([]);
    expect(problems(validate, { ...good, seq: 0 })).not.toEqual([]);
    expect(problems(validate, { ...good, v: 2 })).not.toEqual([]);
  });

  it('what the page parses is what the document allows, and the example frames are frames', async () => {
    const { parseServerMessage } = await import('../src/api/telemetry');
    for (const name of ['TelemetryFrame', 'Pong', 'Error']) {
      const example = telemetryDocument.components.schemas[name]?.example;
      expect(parseServerMessage(JSON.stringify(example)), name).not.toBeNull();
    }
    expect(parseServerMessage(JSON.stringify(telemetryFrame(7, 1234)))?.kind).toBe('telemetry');
  });
});
