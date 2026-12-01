// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

// The types of the API, by hand. docs/api/openapi.json is the contract; what the
// front end needs of it is small, and parse.ts refuses at the boundary anything that
// is not what these say, so the types are a promise that is kept.

export type RtState = 'disconnected' | 'waiting' | 'ok' | 'stale';

export interface RtStatus {
  cycle_count: number;
  mode: number;
  flags: number;
  worst_lateness_ns: number;
  commands_applied: number;
  commands_rejected: number;
}

export interface Telemetry {
  queued: number;
  dropped: number;
  high_water: number;
  capacity: number;
}

export interface StatusResponse {
  rt: { state: RtState; age_ms: number | null };
  status: RtStatus | null;
  telemetry: Telemetry | null;
}

export interface VersionResponse {
  version: string;
  api: 'v1';
  bridge: { major: number; minor: number };
}

export interface HealthResponse {
  status: 'ok';
}

/** Why a request failed, in the terms the interface shows. */
export type ApiErrorKind =
  | 'unreachable' // the daemon did not answer: the network, or it is not running
  | 'timeout' // it did not answer in time
  | 'http' // it answered with an error status
  | 'unexpected' // it answered with something that is not what the contract says
  | 'aborted'; // the request was cancelled by us

export class ApiError extends Error {
  readonly kind: ApiErrorKind;
  readonly status: number | undefined;

  constructor(kind: ApiErrorKind, message: string, status?: number) {
    super(message);
    this.name = 'ApiError';
    this.kind = kind;
    this.status = status;
  }
}
