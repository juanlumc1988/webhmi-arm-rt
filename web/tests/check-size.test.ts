// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

// @vitest-environment node
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import zlib from 'node:zlib';

import { afterEach, beforeEach, describe, expect, it } from 'vitest';

import { check, measure, readBudget } from '../scripts/check-size.mjs';

let dir: string;
let budgetFile: string;

beforeEach(() => {
  dir = fs.mkdtempSync(path.join(os.tmpdir(), 'webhmi-size-'));
  budgetFile = path.join(dir, 'budget.json');
});
afterEach(() => {
  fs.rmSync(dir, { recursive: true, force: true });
});

// Text that gzips to roughly `bytes`: random bytes do not compress, so what is
// written is about what is sent.
function incompressible(bytes: number): Buffer {
  let seed = 12345;
  const out = Buffer.alloc(bytes);
  for (let i = 0; i < bytes; i += 1) {
    seed = (seed * 1103515245 + 12345) & 0x7fffffff;
    out[i] = seed >> 16;
  }
  return out;
}

function build(files: Record<string, string | Buffer>, html: string): string {
  const dist = path.join(dir, 'dist');
  fs.mkdirSync(path.join(dist, 'assets'), { recursive: true });
  fs.writeFileSync(path.join(dist, 'index.html'), html);
  for (const [name, content] of Object.entries(files)) {
    fs.writeFileSync(path.join(dist, name), content);
  }
  return dist;
}

const page = (...refs: string[]) =>
  `<!doctype html><script type="module" src="${refs[0] ?? ''}"></script><link rel="stylesheet" href="${refs[1] ?? ''}">`;

describe('measure', () => {
  it('counts the HTML and every script and stylesheet it names, as gzipped', () => {
    const js = 'console.log(1);\n'.repeat(500);
    const css = 'body{margin:0}\n'.repeat(200);
    const dist = build({ 'assets/app.js': js, 'assets/app.css': css }, page('./assets/app.js', './assets/app.css'));

    const { files, total } = measure(dist);
    expect(files.map((f) => f.name)).toEqual(['index.html', 'assets/app.js', 'assets/app.css']);
    const expected = [fs.readFileSync(path.join(dist, 'index.html')), js, css].map(
      (c) => zlib.gzipSync(c, { level: 9 }).length,
    );
    expect(files.map((f) => f.gzip)).toEqual(expected);
    expect(total).toBe(expected.reduce((a, b) => a + b, 0));
  });

  it('does not count what the page does not name, and counts a file named twice once', () => {
    const dist = build(
      { 'assets/app.js': 'x', 'assets/unused.js': incompressible(100000), 'assets/app.css': 'y' },
      page('./assets/app.js', './assets/app.js') + '<link href="assets/app.css">',
    );
    const { files } = measure(dist);
    expect(files.map((f) => f.name)).toEqual(['index.html', 'assets/app.js', 'assets/app.css']);
  });

  it('ignores addresses that are not files of the build', () => {
    const dist = build(
      { 'assets/app.js': 'x' },
      '<script src="./assets/app.js"></script><a href="https://example.invalid/x.js"></a><a href="//cdn.invalid/y.js"></a><a href="#top"></a>',
    );
    expect(measure(dist).files.map((f) => f.name)).toEqual(['index.html', 'assets/app.js']);
  });

  it('refuses a build that is missing or names a file that is not there', () => {
    expect(() => measure(path.join(dir, 'nothing'))).toThrow(/run the build first/);
    const dist = build({}, page('./assets/missing.js'));
    expect(() => measure(dist)).toThrow(/missing\.js.*not in/);
  });

  it('refuses a page that names a file outside the build', () => {
    const dist = build({}, page('../outside.js'));
    expect(() => measure(dist)).toThrow(/outside the build/);
  });
});

describe('check', () => {
  const withBudget = (bytes: number) =>
    fs.writeFileSync(budgetFile, JSON.stringify({ initial_gzip_bytes: bytes }));

  it('passes at exactly the budget and fails one byte over', () => {
    const dist = build({ 'assets/app.js': incompressible(2000) }, page('./assets/app.js'));
    const { total } = measure(dist);
    withBudget(total);
    expect(check(dist, budgetFile).ok).toBe(true);
    withBudget(total - 1);
    const over = check(dist, budgetFile);
    expect(over.ok).toBe(false);
    expect(over.total).toBe(total);
  });

  it('reports each file and the total against the budget', () => {
    const dist = build({ 'assets/app.js': 'x' }, page('./assets/app.js'));
    withBudget(51200);
    const { lines } = check(dist, budgetFile);
    expect(lines.some((l) => l.includes('assets/app.js'))).toBe(true);
    expect(lines[lines.length - 1]).toMatch(/initial load, gzip.*of 50\.00 KB/);
  });

  it('refuses a budget file that is not a positive whole number', () => {
    for (const bad of ['0', '-5', '1.5', '"big"', 'null']) {
      fs.writeFileSync(budgetFile, `{"initial_gzip_bytes": ${bad}}`);
      expect(() => readBudget(budgetFile)).toThrow(/positive integer/);
    }
  });

  it('is configured with the 50 KB of ADR-0003', () => {
    expect(readBudget(path.join(import.meta.dirname, '..', 'size-budget.json'))).toBe(50 * 1024);
  });
});
