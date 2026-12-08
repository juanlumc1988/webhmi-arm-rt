// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The licence texts of what the front end bundles (docs/adr/0009, section 6), as a check: each
// shipped npm component of licenses/inventory.json has its text in licenses/, and that text is
// the one in node_modules (the whole file, or the head of it when the inventory says "head").
// The C++ test of the inventory holds the rest of it to package.json and its lockfile; the
// texts of what is installed only exist where `npm ci` ran, which is here.
//
//   node scripts/check-licences.mjs [inventory.json] [node_modules] [repository-root]

import fs from 'node:fs';
import path from 'node:path';
import { pathToFileURL } from 'node:url';

/**
 * Compares the licence text of each shipped npm component with the one it was installed with.
 * Returns `{ ok, lines }`: a line for each component, and for each that differs, what is wrong.
 */
export function check(inventoryFile, nodeModules, root) {
  const inventory = JSON.parse(fs.readFileSync(inventoryFile, 'utf8'));
  const lines = [];
  let ok = true;
  let checked = 0;
  for (const component of inventory.components) {
    if (component.fetched_by !== 'npm' || component.shipped !== true) {
      continue;
    }
    checked += 1;
    const upstreamFile = path.join(nodeModules, component.id, component.upstream_license);
    const oursFile = path.join(root, component.license_file);
    if (!fs.existsSync(upstreamFile) || !fs.existsSync(oursFile)) {
      ok = false;
      lines.push(`${component.id}: ${fs.existsSync(upstreamFile) ? oursFile : upstreamFile} does not exist`);
      continue;
    }
    const upstream = fs.readFileSync(upstreamFile, 'utf8');
    const ours = fs.readFileSync(oursFile, 'utf8');
    const same = component.license_text === 'head' ? upstream.startsWith(ours) : upstream === ours;
    if (same && ours.length > 0) {
      lines.push(`${component.id} ${component.version}: ok (${component.license_text})`);
    } else {
      ok = false;
      lines.push(
        `${component.id} ${component.version}: ${component.license_file} is not the licence text installed in ${upstreamFile}`,
      );
    }
  }
  if (checked === 0) {
    ok = false;
    lines.push('the inventory has no shipped npm component: is it the right file?');
  }
  return { ok, lines };
}

if (process.argv[1] !== undefined && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const inventory = process.argv[2] ?? '../licenses/inventory.json';
  const modules = process.argv[3] ?? 'node_modules';
  const root = process.argv[4] ?? '..';
  const result = check(inventory, modules, root);
  for (const line of result.lines) {
    console.log(line);
  }
  process.exit(result.ok ? 0 : 1);
}
