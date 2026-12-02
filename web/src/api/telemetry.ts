// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

// The messages of the telemetry WebSocket, version 1 (docs/api/telemetry-websocket.md), as the
// page takes them. What the server sends is checked here, at the boundary, as the HTTP API's
// answers are in parse.ts: a message that is not what the document says is not a frame, and
// nothing after this has to wonder.
//
// JSON numbers are read as the doubles they become in JavaScript. `value` and `ts_ns` are exact up
// to 2^53 (the clock of the real-time side passes it after about 104 days): the page shows them
// and draws them, it does not do arithmetic on them that needs more.

/** The version of the protocol this page speaks. */
export const PROTOCOL_VERSION = 1;

export interface Signal {
  id: number;
  value: number;
  seq: number;
  ts_ns: number;
  flags: number;
}

export interface TelemetryFrame {
  seq: number;
  ts_ns: number;
  rt_dropped: number;
  coalesced: number;
  signals: Signal[];
}

export type ServerMessage =
  | { kind: 'telemetry'; frame: TelemetryFrame }
  | { kind: 'pong'; id: string | number | null }
  | { kind: 'error'; code: string; message: string }
  /** Valid JSON of a version or a type this page does not know: it is ignored, as the document says. */
  | { kind: 'unknown' };

type Json = Record<string, unknown>;

const isObject = (value: unknown): value is Json =>
  value !== null && typeof value === 'object' && !Array.isArray(value);

// 64-bit fields (the clock of the real-time side) go to 2^64 - 1, which a double holds as 2^64.
const isWhole = (value: unknown, max = 2 ** 64): value is number =>
  typeof value === 'number' && Number.isInteger(value) && value >= 0 && value <= max;

const UINT32 = 4294967295;
const UINT16 = 65535;

function parseSignal(value: unknown): Signal | null {
  if (!isObject(value)) {
    return null;
  }
  const { id, value: v, seq, ts_ns: ts, flags } = value;
  if (
    !isWhole(id, UINT16) ||
    typeof v !== 'number' ||
    !Number.isInteger(v) ||
    !isWhole(seq, UINT32) ||
    !isWhole(ts) ||
    !isWhole(flags, UINT16)
  ) {
    return null;
  }
  return { id, value: v, seq, ts_ns: ts, flags };
}

function parseFrame(json: Json): TelemetryFrame | null {
  const { seq, ts_ns: ts, rt_dropped: dropped, coalesced, signals } = json;
  if (
    !isWhole(seq) ||
    seq < 1 ||
    !isWhole(ts) ||
    !isWhole(dropped, UINT32) ||
    !isWhole(coalesced, UINT32) ||
    !Array.isArray(signals)
  ) {
    return null;
  }
  const parsed: Signal[] = [];
  for (const entry of signals) {
    const signal = parseSignal(entry);
    if (signal === null) {
      return null;
    }
    parsed.push(signal);
  }
  return { seq, ts_ns: ts, rt_dropped: dropped, coalesced, signals: parsed };
}

/**
 * What the server sent, or null if it is not a message of the protocol at all (not JSON, not an
 * object, or a message of this version whose fields are not what the document says).
 */
export function parseServerMessage(text: string): ServerMessage | null {
  let json: unknown;
  try {
    json = JSON.parse(text);
  } catch {
    return null;
  }
  if (!isObject(json) || typeof json['type'] !== 'string' || typeof json['v'] !== 'number') {
    return null;
  }
  if (json['v'] !== PROTOCOL_VERSION) {
    return { kind: 'unknown' };
  }
  switch (json['type']) {
    case 'telemetry': {
      const frame = parseFrame(json);
      return frame === null ? null : { kind: 'telemetry', frame };
    }
    case 'pong': {
      const id = json['id'];
      if (id === undefined) {
        return { kind: 'pong', id: null };
      }
      return typeof id === 'string' || typeof id === 'number' ? { kind: 'pong', id } : null;
    }
    case 'error': {
      const { code, message } = json;
      return typeof code === 'string' && typeof message === 'string'
        ? { kind: 'error', code, message }
        : null;
    }
    default:
      return { kind: 'unknown' };
  }
}

/** The ping a page sends: with an id, which the pong repeats. */
export const pingMessage = (id: string): string =>
  JSON.stringify({ v: PROTOCOL_VERSION, type: 'ping', id });

/** The address of the WebSocket, from the address of the page: relative to it, as the API's are. */
export function telemetryUrl(page: Pick<Location, 'href'>): string {
  const url = new URL('api/v1/telemetry', page.href);
  url.protocol = url.protocol === 'https:' ? 'wss:' : 'ws:';
  url.hash = '';
  return url.href;
}
