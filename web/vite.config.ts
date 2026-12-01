// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import preact from '@preact/preset-vite';
import { defineConfig } from 'vitest/config';

// Where `npm run dev` sends /api: the development mock by default
// (`npm run mock`), or a real daemon with WEBHMI_API=http://board:8080.
const api = process.env['WEBHMI_API'] ?? 'http://127.0.0.1:8081';

export default defineConfig({
  // Relative, so the files work wherever the daemon serves them from.
  base: './',
  plugins: [preact()],
  build: {
    target: 'es2020',
    outDir: 'dist',
    emptyOutDir: true,
    sourcemap: false,
    // One stylesheet: one request fewer, and the budget is for the total anyway.
    cssCodeSplit: false,
    reportCompressedSize: true,
  },
  server: {
    proxy: { '/api': api },
  },
  preview: {
    proxy: { '/api': api },
  },
  test: {
    environment: 'happy-dom',
    include: ['tests/**/*.test.{ts,tsx}'],
    // A test that hangs is a failure, not a CI job that runs for six hours.
    testTimeout: 10000,
  },
});
