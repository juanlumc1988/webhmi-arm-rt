// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

export function measure(dist: string): { files: { name: string; gzip: number }[]; total: number };
export function readBudget(file: string): number;
export function check(
  dist: string,
  budgetFile: string,
): { ok: boolean; lines: string[]; total: number; budget: number };
