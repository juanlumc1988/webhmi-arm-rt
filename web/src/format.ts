// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

// How numbers are shown. English, with a grouping of thousands: the interface is for
// people at a panel, and a counter of nine digits has to be readable.

const grouped = new Intl.NumberFormat('en', { useGrouping: true, maximumFractionDigits: 0 });

export function formatCount(n: number): string {
  return grouped.format(n);
}

interface Unit {
  readonly name: string;
  readonly factor: number;
  readonly digits: number;
  /** The unit is used while the rounded value stays below this. */
  readonly below: number;
}

// "12.50" is "12.5", and "3.0" is "3".
const trimmed = (value: number, digits: number): string =>
  value.toFixed(digits).replace(/\.0+$/, '').replace(/(\.\d*?)0+$/, '$1');

// The first unit in which the value, as it will be written, is under that unit's
// limit. Judged after rounding, so that 999.96 µs is "1 ms" and not "1000 µs".
function scaled(value: number, units: readonly Unit[]): string {
  for (const unit of units) {
    const written = Number((value / unit.factor).toFixed(unit.digits));
    if (written < unit.below) {
      return `${trimmed(value / unit.factor, unit.digits)} ${unit.name}`;
    }
  }
  const last = units[units.length - 1] as Unit;
  return `${trimmed(value / last.factor, last.digits)} ${last.name}`;
}

const NANOSECONDS: readonly Unit[] = [
  { name: 'ns', factor: 1, digits: 0, below: 1000 },
  { name: 'µs', factor: 1e3, digits: 1, below: 1000 },
  { name: 'ms', factor: 1e6, digits: 1, below: 1000 },
  { name: 's', factor: 1e9, digits: 1, below: Infinity },
];

/** A duration given in nanoseconds: "850 ns", "38.5 µs", "1.2 ms", "3.4 s". */
export function formatNanoseconds(ns: number): string {
  return scaled(ns, NANOSECONDS);
}

const MILLISECONDS: readonly Unit[] = [
  { name: 'ms', factor: 1, digits: 2, below: 1 },
  { name: 'ms', factor: 1, digits: 0, below: 1000 },
  { name: 's', factor: 1e3, digits: 1, below: 60 },
  { name: 'min', factor: 6e4, digits: 1, below: 60 },
  { name: 'h', factor: 3.6e6, digits: 1, below: Infinity },
];

/** An age given in milliseconds, which may be a fraction: "0.2 ms", "850 ms", "5.3 s", "2 min". */
export function formatAge(ms: number): string {
  return scaled(ms, MILLISECONDS);
}

/** Flags as the bit pattern they are: "0x00000005". */
export function formatFlags(flags: number): string {
  return `0x${flags.toString(16).toUpperCase().padStart(8, '0')}`;
}

// The operating mode, as the document describes it (0 idle, 1 run, 2 calibrate, 3
// safe). A number this does not know is still shown, as what it is.
export const MODES = ['idle', 'run', 'calibrate', 'safe'] as const;

export function formatMode(mode: number): string {
  const name = MODES[mode];
  return name === undefined ? `mode ${mode}` : `${name} (${mode})`;
}
