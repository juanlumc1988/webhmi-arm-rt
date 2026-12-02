// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { describe, expect, it } from 'vitest';

import { parseServerMessage, pingMessage, telemetryUrl } from '../src/api/telemetry';
import { frame } from './fake-websocket';

describe('the messages the server sends', () => {
  it('a telemetry frame, with every field as the document says', () => {
    const message = parseServerMessage(frame(12, [[1, -5], [2, 7]], { rt_dropped: 3, coalesced: 5 }));
    expect(message).toEqual({
      kind: 'telemetry',
      frame: {
        seq: 12,
        ts_ns: 12_000_000,
        rt_dropped: 3,
        coalesced: 5,
        signals: [
          { id: 1, value: -5, seq: 120, ts_ns: 12_000_000, flags: 0 },
          { id: 2, value: 7, seq: 120, ts_ns: 12_000_000, flags: 0 },
        ],
      },
    });
  });

  it('a frame with no signals is a frame, and one with the extremes of every field is too', () => {
    expect(parseServerMessage(frame(1, []))?.kind).toBe('telemetry');
    const extreme = JSON.stringify({
      v: 1, type: 'telemetry', seq: 18446744073709551615, ts_ns: 18446744073709551615, rt_dropped: 4294967295, coalesced: 4294967295,
      signals: [{ id: 65535, value: -9223372036854775808, seq: 4294967295, ts_ns: 18446744073709551615, flags: 65535 }],
    });
    expect(parseServerMessage(extreme)?.kind).toBe('telemetry');
  });

  it('a field it does not know is ignored, so that the protocol can grow without a new version', () => {
    const grown = JSON.parse(frame(1)) as Record<string, unknown>;
    grown['later'] = { anything: [1, 2] };
    (grown['signals'] as Array<Record<string, unknown>>)[0]!['unit'] = 'rpm';
    expect(parseServerMessage(JSON.stringify(grown))?.kind).toBe('telemetry');
  });

  it('refuses a frame that is not what the document says, field by field', () => {
    const base = JSON.parse(frame(1)) as Record<string, unknown>;
    const broken: Array<[string, (m: Record<string, unknown>) => void]> = [
      ['no seq', (m) => delete m['seq']],
      ['seq 0 (they are numbered from 1)', (m) => { m['seq'] = 0; }],
      ['seq a string', (m) => { m['seq'] = '1'; }],
      ['seq a fraction', (m) => { m['seq'] = 1.5; }],
      ['seq negative', (m) => { m['seq'] = -1; }],
      ['no ts_ns', (m) => delete m['ts_ns']],
      ['rt_dropped above 2^32', (m) => { m['rt_dropped'] = 4294967296; }],
      ['coalesced negative', (m) => { m['coalesced'] = -1; }],
      ['signals not a list', (m) => { m['signals'] = {}; }],
      ['no signals', (m) => delete m['signals']],
      ['a signal not an object', (m) => { m['signals'] = [1]; }],
      ['a signal with no id', (m) => { m['signals'] = [{ value: 1, seq: 1, ts_ns: 1, flags: 0 }]; }],
      ['a signal id above 65535', (m) => { m['signals'] = [{ id: 65536, value: 1, seq: 1, ts_ns: 1, flags: 0 }]; }],
      ['a signal value a string', (m) => { m['signals'] = [{ id: 1, value: '1', seq: 1, ts_ns: 1, flags: 0 }]; }],
      ['a signal value a fraction', (m) => { m['signals'] = [{ id: 1, value: 1.5, seq: 1, ts_ns: 1, flags: 0 }]; }],
      ['a signal seq above 2^32', (m) => { m['signals'] = [{ id: 1, value: 1, seq: 4294967296, ts_ns: 1, flags: 0 }]; }],
      ['a signal flags above 65535', (m) => { m['signals'] = [{ id: 1, value: 1, seq: 1, ts_ns: 1, flags: 65536 }]; }],
    ];
    for (const [what, change] of broken) {
      const message = structuredClone(base);
      change(message);
      expect(parseServerMessage(JSON.stringify(message)), what).toBeNull();
    }
  });

  it('a pong, with or without the id of its ping', () => {
    expect(parseServerMessage('{"v":1,"type":"pong"}')).toEqual({ kind: 'pong', id: null });
    expect(parseServerMessage('{"v":1,"type":"pong","id":"a1"}')).toEqual({ kind: 'pong', id: 'a1' });
    expect(parseServerMessage('{"v":1,"type":"pong","id":-7}')).toEqual({ kind: 'pong', id: -7 });
    expect(parseServerMessage('{"v":1,"type":"pong","id":{}}')).toBeNull();
  });

  it('an error, with its code and its words', () => {
    expect(parseServerMessage('{"v":1,"type":"error","code":"bad_json","message":"no"}')).toEqual({ kind: 'error', code: 'bad_json', message: 'no' });
    expect(parseServerMessage('{"v":1,"type":"error","code":"bad_json"}')).toBeNull();
    expect(parseServerMessage('{"v":1,"type":"error","code":1,"message":"x"}')).toBeNull();
  });

  it('a version or a type it does not know is "unknown", to be ignored; what is not a message at all is null', () => {
    expect(parseServerMessage('{"v":2,"type":"telemetry","seq":1}')).toEqual({ kind: 'unknown' });
    expect(parseServerMessage('{"v":1,"type":"subscribed"}')).toEqual({ kind: 'unknown' });
    for (const text of ['', 'hello', '[]', '1', 'null', '{}', '{"v":"1","type":"pong"}', '{"v":1}', '{"type":"pong"}', '{"v":1,"type":5}', '{"v":1,']) {
      expect(parseServerMessage(text), text).toBeNull();
    }
  });
});

describe('what the page says, and where', () => {
  it('a ping carries an id and nothing else of its own', () => {
    expect(JSON.parse(pingMessage('7'))).toEqual({ v: 1, type: 'ping', id: '7' });
  });

  it('the address is the API\'s, relative to the page, with the scheme of the page', () => {
    expect(telemetryUrl({ href: 'http://127.0.0.1:8080/#/telemetry' })).toBe('ws://127.0.0.1:8080/api/v1/telemetry');
    expect(telemetryUrl({ href: 'https://board.local/hmi/index.html?x=1#/status' })).toBe('wss://board.local/hmi/api/v1/telemetry');
  });
});
