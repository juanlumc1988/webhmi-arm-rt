// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Precompresses the built front end: beside each text file of dist/ (HTML, scripts,
// stylesheets, ...) a `.gz` of it, once, at build time and at the best level, so that
// the daemon never spends the board's CPU compressing a file. webhmid sends the `.gz`
// to a client that accepts gzip and the file itself to one that does not
// (http/static_site.h): the two are one resource to it, `x.js` and `x.js.gz`.
//
//   node scripts/precompress.mjs [dist]
//
// Only what is worth it is compressed: a file already compressed (an image, a font) is
// left alone, and a `.gz` that would not be smaller than its file is not written, since
// sending more bytes for compressing is not what the client asked for. What is written
// is read back and has to unzip to exactly the file, or the script fails: a bad
// compressed file would reach every browser as a broken page.

import fs from 'node:fs';
import path from 'node:path';
import zlib from 'node:zlib';
import { pathToFileURL } from 'node:url';

// The types that are text, and so compress: the same list the daemon gives a
// "; charset=utf-8" (src/http/static_site.cpp), plus the vector images.
const COMPRESSIBLE = new Set([
  '.html', '.htm', '.js', '.mjs', '.css', '.json', '.map', '.webmanifest', '.txt', '.xml', '.svg',
]);

function* files(dir) {
  for (const entry of fs.readdirSync(dir, { withFileTypes: true }).sort((a, b) => a.name.localeCompare(b.name))) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) {
      yield* files(full);
    } else if (entry.isFile()) {
      yield full;
    }
  }
}

/**
 * Writes `<file>.gz` beside every compressible file of `dist` for which it is
 * smaller. Returns what was done and what was not, with the reason.
 */
export function precompress(dist) {
  if (!fs.existsSync(dist) || !fs.statSync(dist).isDirectory()) {
    throw new Error(`${dist} is not a directory: run the build first`);
  }
  const compressed = [];
  const skipped = [];
  for (const file of files(dist)) {
    const name = path.relative(dist, file).split(path.sep).join('/');
    if (name.endsWith('.gz')) {
      continue; // the output of an earlier run, not an input
    }
    if (!COMPRESSIBLE.has(path.extname(file).toLowerCase())) {
      skipped.push({ name, reason: 'not a text type' });
      continue;
    }
    const original = fs.readFileSync(file);
    // Level 9, and no name or time in the header (Node writes none), so that the same
    // input is the same bytes: a file whose content has not changed keeps its ETag.
    const gzip = zlib.gzipSync(original, { level: 9 });
    if (gzip.length >= original.length) {
      fs.rmSync(`${file}.gz`, { force: true }); // one left by an earlier build of other content
      skipped.push({ name, reason: 'not smaller compressed' });
      continue;
    }
    if (!zlib.gunzipSync(gzip).equals(original)) {
      throw new Error(`${name}: the compressed file does not unzip to the original`);
    }
    fs.writeFileSync(`${file}.gz`, gzip);
    compressed.push({ name, original: original.length, gzip: gzip.length });
  }
  return { compressed, skipped };
}

if (import.meta.url === pathToFileURL(process.argv[1] ?? '').href) {
  try {
    const { compressed, skipped } = precompress(process.argv[2] ?? 'dist');
    for (const f of compressed) {
      console.log(`  ${f.name.padEnd(40)} ${String(f.original).padStart(8)} -> ${String(f.gzip).padStart(8)}`);
    }
    for (const f of skipped) {
      console.log(`  ${f.name.padEnd(40)} left alone: ${f.reason}`);
    }
  } catch (error) {
    console.error(`precompress: ${error.message}`);
    process.exit(2);
  }
}
