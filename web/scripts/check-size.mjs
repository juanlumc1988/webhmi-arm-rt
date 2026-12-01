// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The size budget of ADR-0003, as a check: the initial load of the built front
// end (the HTML and every script and stylesheet it names, gzipped as they are sent)
// must fit in the budget of size-budget.json. CI runs this on every build, so the
// budget is a fact about the build and not an intention.
//
//   node scripts/check-size.mjs [dist] [size-budget.json]

import fs from 'node:fs';
import path from 'node:path';
import zlib from 'node:zlib';
import { pathToFileURL } from 'node:url';

const gzipSize = (buffer) => zlib.gzipSync(buffer, { level: 9 }).length;

/** The files the HTML names with src= or href=, relative to the HTML's directory. */
function referencedFiles(html) {
  const found = [];
  for (const match of html.matchAll(/\b(?:src|href)\s*=\s*["']([^"'#?]+)["']/g)) {
    const target = match[1];
    if (!/^(?:[a-z][a-z0-9+.-]*:|\/\/)/i.test(target)) {
      found.push(target);
    }
  }
  return found;
}

/**
 * Measures the initial load of the build in `dist`. Returns the files, each with
 * its gzipped size, and the total. Throws if the build is missing or names a file
 * that is not in it (a build that would 404).
 */
export function measure(dist) {
  const indexPath = path.join(dist, 'index.html');
  if (!fs.existsSync(indexPath)) {
    throw new Error(`${indexPath} does not exist: run the build first`);
  }
  const html = fs.readFileSync(indexPath);
  const names = ['index.html', ...referencedFiles(html.toString('utf8'))];
  const files = [];
  const seen = new Set();
  for (const name of names) {
    const normal = path.posix.normalize(name.replace(/^\.\//, ''));
    if (normal.startsWith('..') || path.isAbsolute(normal) || seen.has(normal)) {
      if (normal.startsWith('..') || path.isAbsolute(normal)) {
        throw new Error(`index.html names '${name}', which is outside the build`);
      }
      continue;
    }
    seen.add(normal);
    const file = path.join(dist, normal);
    if (!fs.existsSync(file)) {
      throw new Error(`index.html names '${name}', which is not in ${dist}`);
    }
    files.push({ name: normal, gzip: gzipSize(fs.readFileSync(file)) });
  }
  return { files, total: files.reduce((sum, f) => sum + f.gzip, 0) };
}

/** The budget of size-budget.json, in bytes. */
export function readBudget(file) {
  const budget = JSON.parse(fs.readFileSync(file, 'utf8')).initial_gzip_bytes;
  if (!Number.isInteger(budget) || budget <= 0) {
    throw new Error(`${file}: initial_gzip_bytes must be a positive integer`);
  }
  return budget;
}

const kb = (bytes) => `${(bytes / 1024).toFixed(2)} KB`;

/** The report, as lines, and whether the build is within the budget. */
export function check(dist, budgetFile) {
  const budget = readBudget(budgetFile);
  const { files, total } = measure(dist);
  const lines = files.map((f) => `  ${f.name.padEnd(40)} ${kb(f.gzip).padStart(10)}`);
  lines.push(`  ${'initial load, gzip'.padEnd(40)} ${kb(total).padStart(10)}  of ${kb(budget)}`);
  return { ok: total <= budget, lines, total, budget };
}

if (import.meta.url === pathToFileURL(process.argv[1] ?? '').href) {
  try {
    const result = check(process.argv[2] ?? 'dist', process.argv[3] ?? 'size-budget.json');
    console.log(result.lines.join('\n'));
    if (!result.ok) {
      console.error(`over the budget by ${kb(result.total - result.budget)} (ADR-0003)`);
      process.exit(1);
    }
    console.log('within the budget');
  } catch (error) {
    console.error(`check-size: ${error.message}`);
    process.exit(2);
  }
}
