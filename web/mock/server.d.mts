// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

export const SCENARIOS: readonly string[];

export interface MockStatus {
  rt: { age_ms: number | null; state: string };
  status: Record<string, number> | null;
  telemetry: Record<string, number> | null;
}

export function statusFor(scenario: string, elapsedMs: number): MockStatus;

export const TELEMETRY_PATH: string;
export const TELEMETRY_HZ: number;

export interface MockSignal {
  id: number;
  value: number;
  seq: number;
  ts_ns: number;
  flags: number;
}

export interface MockFrame {
  v: number;
  type: string;
  seq: number;
  ts_ns: number;
  rt_dropped: number;
  coalesced: number;
  signals: MockSignal[];
}

export function telemetryFrame(n: number, elapsedMs: number): MockFrame;

export interface Mock {
  readonly paths: string[];
  /** Clients of the telemetry WebSocket, now. */
  readonly clients: number;
  /** The sessions there are now (auth `password`). */
  readonly sessions: number;
  listen(port?: number, host?: string): Promise<number>;
  close(): Promise<void>;
  setScenario(name: string): void;
}

export const SESSION_COOKIE: string;

export interface MockOptions {
  scenario?: string;
  now?: () => number;
  /** How the API identifies who asks: no login, or the cookie of a login. */
  auth?: 'none' | 'password';
  /** The role of everyone, when there is no login. */
  anonymousRole?: 'viewer' | 'operator';
  /** The users, when there is a login. */
  users?: Record<string, { password: string; role: 'viewer' | 'operator' }>;
}

export function createMock(options?: MockOptions): Mock;
