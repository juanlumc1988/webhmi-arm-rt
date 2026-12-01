// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

import { render } from 'preact';

import { App } from './App';
import './styles.css';

const root = document.getElementById('app');
if (root === null) {
  throw new Error('index.html has no #app to render into');
}
render(<App />, root);
