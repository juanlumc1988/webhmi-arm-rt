// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

export function check(
  inventoryFile: string,
  nodeModules: string,
  root: string,
): { ok: boolean; lines: string[] };
