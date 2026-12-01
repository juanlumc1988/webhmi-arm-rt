// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { describe, expect, it } from 'vitest';

import { formatAge, formatCount, formatFlags, formatMode, formatNanoseconds } from '../src/format';

describe('formatNanoseconds', () => {
  it('chooses the unit a person reads', () => {
    expect(formatNanoseconds(0)).toBe('0 ns');
    expect(formatNanoseconds(850)).toBe('850 ns');
    expect(formatNanoseconds(999)).toBe('999 ns');
    expect(formatNanoseconds(1000)).toBe('1 µs');
    expect(formatNanoseconds(38_500)).toBe('38.5 µs');
    expect(formatNanoseconds(246_825)).toBe('246.8 µs');
    expect(formatNanoseconds(1_200_000)).toBe('1.2 ms');
    expect(formatNanoseconds(3_400_000_000)).toBe('3.4 s');
    expect(formatNanoseconds(125_000_000_000)).toBe('125 s');
  });

  it('moves up a unit when rounding would write 1000', () => {
    expect(formatNanoseconds(999_960)).toBe('1 ms');
    expect(formatNanoseconds(999_949)).toBe('999.9 µs');
    expect(formatNanoseconds(999_960_000)).toBe('1 s');
  });
});

describe('formatAge', () => {
  it('keeps the fractions of a millisecond and then the unit a person reads', () => {
    expect(formatAge(0)).toBe('0 ms');
    expect(formatAge(0.2)).toBe('0.2 ms');
    expect(formatAge(0.25)).toBe('0.25 ms');
    expect(formatAge(0.999)).toBe('1 ms');
    expect(formatAge(1)).toBe('1 ms');
    expect(formatAge(850)).toBe('850 ms');
    expect(formatAge(1000)).toBe('1 s');
    expect(formatAge(5300)).toBe('5.3 s');
    expect(formatAge(59_949)).toBe('59.9 s');
    expect(formatAge(60_000)).toBe('1 min');
    expect(formatAge(120_000)).toBe('2 min');
    expect(formatAge(3_600_000)).toBe('1 h');
  });

  it('moves up a unit when rounding would write the next one', () => {
    expect(formatAge(999.6)).toBe('1 s');
    expect(formatAge(59_960)).toBe('1 min');
  });
});

describe('formatCount, formatFlags and formatMode', () => {
  it('groups the digits of a counter', () => {
    expect(formatCount(0)).toBe('0');
    expect(formatCount(999)).toBe('999');
    expect(formatCount(1000)).toBe('1,000');
    expect(formatCount(123_456_789)).toBe('123,456,789');
  });

  it('shows the flags as the bit pattern they are', () => {
    expect(formatFlags(0)).toBe('0x00000000');
    expect(formatFlags(5)).toBe('0x00000005');
    expect(formatFlags(0xdeadbeef)).toBe('0xDEADBEEF');
  });

  it('names the modes the document lists and shows any other as what it is', () => {
    expect(formatMode(0)).toBe('idle (0)');
    expect(formatMode(1)).toBe('run (1)');
    expect(formatMode(2)).toBe('calibrate (2)');
    expect(formatMode(3)).toBe('safe (3)');
    expect(formatMode(4)).toBe('mode 4');
    expect(formatMode(4_000_000_000)).toBe('mode 4000000000');
  });
});
