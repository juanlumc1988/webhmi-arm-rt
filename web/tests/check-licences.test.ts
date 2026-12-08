// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

// @vitest-environment node
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

import { afterEach, beforeEach, describe, expect, it } from 'vitest';

import { check } from '../scripts/check-licences.mjs';

let dir: string;
let inventory: string;
let modules: string;

const MIT = 'MIT License\n\nCopyright (c) 2020 Someone\n\nPermission is hereby granted, free of charge.\n';

function write(file: string, text: string): void {
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, text);
}

function inventoryOf(components: object[]): void {
  write(inventory, JSON.stringify({ format: 1, components }));
}

const lib = (extra: object = {}) => ({
  id: 'lib',
  fetched_by: 'npm',
  version: '1.2.3',
  shipped: true,
  license_file: 'licenses/lib.LICENSE',
  upstream_license: 'LICENSE',
  license_text: 'whole',
  ...extra,
});

beforeEach(() => {
  dir = fs.mkdtempSync(path.join(os.tmpdir(), 'webhmi-lic-'));
  inventory = path.join(dir, 'licenses', 'inventory.json');
  modules = path.join(dir, 'node_modules');
});
afterEach(() => {
  fs.rmSync(dir, { recursive: true, force: true });
});

describe('check-licences', () => {
  it('passes when the text is the one that was installed', () => {
    inventoryOf([lib()]);
    write(path.join(dir, 'licenses/lib.LICENSE'), MIT);
    write(path.join(modules, 'lib/LICENSE'), MIT);
    const result = check(inventory, modules, dir);
    expect(result.ok).toBe(true);
    expect(result.lines).toEqual(['lib 1.2.3: ok (whole)']);
  });

  it('fails when the installed text is another one, however little', () => {
    inventoryOf([lib()]);
    write(path.join(dir, 'licenses/lib.LICENSE'), MIT);
    write(path.join(modules, 'lib/LICENSE'), MIT.replace('2020', '2025'));
    const result = check(inventory, modules, dir);
    expect(result.ok).toBe(false);
    expect(result.lines[0]).toContain('is not the licence text installed');
  });

  it('accepts the head of a file when the inventory says so, and only the head', () => {
    inventoryOf([lib({ license_text: 'head' })]);
    write(path.join(dir, 'licenses/lib.LICENSE'), MIT);
    write(path.join(modules, 'lib/LICENSE'), `${MIT}\n# Licenses of what it bundles\n`);
    expect(check(inventory, modules, dir).ok).toBe(true);
    write(path.join(modules, 'lib/LICENSE'), `# A new heading\n${MIT}`);
    expect(check(inventory, modules, dir).ok).toBe(false);
  });

  it('fails for a file that is not there, on either side', () => {
    inventoryOf([lib()]);
    write(path.join(modules, 'lib/LICENSE'), MIT);
    expect(check(inventory, modules, dir).ok).toBe(false); // ours is missing
    write(path.join(dir, 'licenses/lib.LICENSE'), MIT);
    fs.rmSync(path.join(modules, 'lib'), { recursive: true });
    expect(check(inventory, modules, dir).ok).toBe(false); // theirs is missing
  });

  it('fails for an empty text, and for an inventory with nothing to check', () => {
    inventoryOf([lib()]);
    write(path.join(dir, 'licenses/lib.LICENSE'), '');
    write(path.join(modules, 'lib/LICENSE'), '');
    expect(check(inventory, modules, dir).ok).toBe(false);
    inventoryOf([lib({ shipped: false }), lib({ id: 'other', fetched_by: 'cmake' })]);
    expect(check(inventory, modules, dir).ok).toBe(false);
  });

  it('passes on the real inventory and the real node_modules', () => {
    const root = path.resolve(__dirname, '..', '..');
    const result = check(path.join(root, 'licenses/inventory.json'), path.join(root, 'web/node_modules'), root);
    expect(result.lines).toEqual(['preact 10.29.8: ok (whole)', 'vite 7.3.8: ok (head)']);
    expect(result.ok).toBe(true);
  });
});
