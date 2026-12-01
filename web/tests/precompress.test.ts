// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

// @vitest-environment node
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import zlib from 'node:zlib';

import { afterEach, beforeEach, describe, expect, it } from 'vitest';

import { precompress } from '../scripts/precompress.mjs';

let dist: string;
beforeEach(() => {
  dist = fs.mkdtempSync(path.join(os.tmpdir(), 'webhmi-gz-'));
});
afterEach(() => {
  fs.rmSync(dist, { recursive: true, force: true });
});

const write = (name: string, content: string | Buffer) => {
  fs.mkdirSync(path.dirname(path.join(dist, name)), { recursive: true });
  fs.writeFileSync(path.join(dist, name), content);
};
const read = (name: string) => fs.readFileSync(path.join(dist, name));
const exists = (name: string) => fs.existsSync(path.join(dist, name));

const text = 'function render() { return document.body; }\n'.repeat(100);

// Bytes that do not compress.
function noise(bytes: number): Buffer {
  let seed = 99;
  const out = Buffer.alloc(bytes);
  for (let i = 0; i < bytes; i += 1) {
    seed = (seed * 1103515245 + 12345) & 0x7fffffff;
    out[i] = seed >> 16;
  }
  return out;
}

describe('precompress', () => {
  it('writes a .gz beside each text file, which unzips to exactly the file', () => {
    write('index.html', `<html>${text}</html>`);
    write('assets/app.js', text);
    write('assets/app.css', 'body { margin: 0 }\n'.repeat(100));
    write('icon.svg', `<svg>${'<path d="M0 0"/>'.repeat(100)}</svg>`);

    const { compressed } = precompress(dist);
    expect(compressed.map((f) => f.name).sort()).toEqual(
      ['assets/app.css', 'assets/app.js', 'icon.svg', 'index.html'],
    );
    for (const f of compressed) {
      expect(zlib.gunzipSync(read(`${f.name}.gz`)).equals(read(f.name))).toBe(true);
      expect(f.gzip).toBe(read(`${f.name}.gz`).length);
      expect(f.gzip).toBeLessThan(f.original);
    }
  });

  it('leaves alone what is not text, and says why', () => {
    write('logo.png', noise(2000));
    write('font.woff2', noise(2000));
    write('app.js', text);
    const { skipped } = precompress(dist);
    expect(skipped).toEqual([
      { name: 'font.woff2', reason: 'not a text type' },
      { name: 'logo.png', reason: 'not a text type' },
    ]);
    expect(exists('logo.png.gz')).toBe(false);
    expect(exists('font.woff2.gz')).toBe(false);
    expect(exists('app.js.gz')).toBe(true);
  });

  it('does not write a .gz that is not smaller, and removes one left by an earlier build', () => {
    write('tiny.js', 'x');
    write('stale.js', 'y');
    write('stale.js.gz', 'left over from a build of other content');
    const { compressed, skipped } = precompress(dist);
    expect(compressed).toEqual([]);
    expect(skipped.map((s) => s.reason)).toEqual(['not smaller compressed', 'not smaller compressed']);
    expect(exists('tiny.js.gz')).toBe(false);
    expect(exists('stale.js.gz')).toBe(false);
  });

  it('does not write a .gz that is exactly as big as the file either', () => {
    // 100 bytes of noise and 28 of one letter come to exactly 128 bytes, and so
    // does their gzip: nothing is gained, and the client is sent the file.
    const equal = Buffer.concat([noise(100), Buffer.alloc(28, 120)]);
    expect(zlib.gzipSync(equal, { level: 9 }).length).toBe(equal.length);
    write('equal.js', equal);
    expect(precompress(dist).skipped).toEqual([{ name: 'equal.js', reason: 'not smaller compressed' }]);
    expect(exists('equal.js.gz')).toBe(false);
  });

  it('is the same bytes every time, with no time or name in the header', () => {
    write('app.js', text);
    precompress(dist);
    const first = read('app.js.gz');
    fs.rmSync(path.join(dist, 'app.js.gz'));
    precompress(dist);
    expect(read('app.js.gz').equals(first)).toBe(true);
    expect(first.subarray(0, 2)).toEqual(Buffer.from([0x1f, 0x8b]));
    expect(first.readUInt32LE(4)).toBe(0); // modification time
    expect((first[3] ?? 0) & 0x08).toBe(0); // no file name
  });

  it('is idempotent: a second run does not compress the compressed files', () => {
    write('app.js', text);
    precompress(dist);
    const again = precompress(dist);
    expect(exists('app.js.gz.gz')).toBe(false);
    expect(again.compressed.map((f) => f.name)).toEqual(['app.js']);
    expect(fs.readdirSync(dist).sort()).toEqual(['app.js', 'app.js.gz']);
  });

  it('writes the .gz at the best level', () => {
    write('app.js', text);
    precompress(dist);
    expect(read('app.js.gz').length).toBe(zlib.gzipSync(read('app.js'), { level: 9 }).length);
  });

  it('refuses a directory that is not there', () => {
    expect(() => precompress(path.join(dist, 'nothing'))).toThrow(/run the build first/);
    write('a-file', 'x');
    expect(() => precompress(path.join(dist, 'a-file'))).toThrow(/not a directory/);
  });

  it('treats the case of an extension as the same', () => {
    write('APP.JS', text);
    expect(precompress(dist).compressed.map((f) => f.name)).toEqual(['APP.JS']);
  });

  it('does not touch the originals', () => {
    write('app.js', text);
    precompress(dist);
    expect(read('app.js').toString()).toBe(text);
  });
});
