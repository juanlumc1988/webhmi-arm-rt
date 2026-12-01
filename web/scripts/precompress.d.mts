// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

export function precompress(dist: string): {
  compressed: { name: string; original: number; gzip: number }[];
  skipped: { name: string; reason: string }[];
};
