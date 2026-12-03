// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The "done when" of milestone M2, as a program: a browser shows the status of the
// real-time side, from the real parts, none of them faked.
//
//   the RT simulator (a process)  ->  shared memory  ->  webhmid (a process)
//        ->  HTTP, the front end served gzipped  ->  a real browser
//
// The two programs are given as commands, so that the same check runs on the host and,
// with `qemu-arm -L /usr/arm-linux-gnueabihf` in front of them, under QEMU:
//
//   node e2e/smoke.mjs --daemon "../build/webhmid" --rt-sim "../build/webhmi-rt-sim" \
//                      --passwd "../build/webhmi-passwd"
//   node e2e/smoke.mjs --daemon "qemu-arm -L /usr/arm-linux-gnueabihf ../build-armv7/webhmid" \
//                      --rt-sim "qemu-arm -L /usr/arm-linux-gnueabihf ../build-armv7/webhmi-rt-sim" \
//                      --passwd "qemu-arm -L /usr/arm-linux-gnueabihf ../build-armv7/webhmi-passwd"
//
// The browser is the system's Chrome (`channel: chrome`, which is on the CI runners), or
// the one WEBHMI_CHROME names. What it checks, in order:
//
//   1. the page loads, with no error in the console, and its files come gzipped;
//   2. it shows the real-time side running, and the cycle counter advances;
//   3. what the daemon answers to the page validates against docs/api/openapi.json;
//   4. when the real-time process goes away it says so, and when it comes back, as a new
//      process, the page follows it;
//   5. the telemetry view shows the signals the simulator produces, changing, the frames that
//      reach the page validate against docs/api/telemetry-websocket.json, and when the
//      real-time process goes the page says the stream is paused (not that it is lost) and
//      follows it when it comes back;
//   6. with `auth.mode` `password` (a second daemon on the same real-time side, with the credentials
//      made by webhmi-passwd): the page shows a form and nothing else, a wrong password is refused,
//      an operator signs in and sends a command that the simulator carries out (the mode on the page
//      changes), a viewer is shown the state and no controls and its command is refused, signing out
//      brings the form back, the browser reports no violation of the Content-Security-Policy and
//      no error in the console, and the audit log says who did what;
//   7. the daemons stop cleanly on SIGTERM.

import { spawn, spawnSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

import Ajv from 'ajv';
import { chromium } from 'playwright-core';

const here = path.dirname(fileURLToPath(import.meta.url));

function parseArguments(argv) {
  const options = {
    daemon: undefined,
    rtSim: undefined,
    passwd: undefined,
    dist: path.join(here, '..', 'dist'),
    openapi: path.join(here, '..', '..', 'docs', 'api', 'openapi.json'),
    telemetry: path.join(here, '..', '..', 'docs', 'api', 'telemetry-websocket.json'),
    // Under an emulator everything is slow: the budgets are for that.
    slow: 1,
  };
  for (let i = 0; i < argv.length; i += 2) {
    const name = argv[i];
    const value = argv[i + 1];
    const key = { '--daemon': 'daemon', '--rt-sim': 'rtSim', '--passwd': 'passwd', '--dist': 'dist', '--openapi': 'openapi', '--slow': 'slow' }[name];
    if (key === undefined || value === undefined) {
      throw new Error(`bad or incomplete option '${name}'\nusage: node e2e/smoke.mjs --daemon CMD --rt-sim CMD --passwd CMD [--dist DIR] [--openapi FILE] [--slow N]`);
    }
    options[key] = key === 'slow' ? Number(value) : value;
  }
  if (options.daemon === undefined || options.rtSim === undefined || options.passwd === undefined) {
    throw new Error('--daemon, --rt-sim and --passwd are needed');
  }
  if (!(options.slow >= 1)) {
    throw new Error('--slow is a number, 1 or more');
  }
  return options;
}

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

/** A program run as a child, with what it writes kept and waited on. */
class Program {
  constructor(label, command, args) {
    const words = command.trim().split(/\s+/);
    this.label = label;
    this.out = '';
    this.err = '';
    this.child = spawn(words[0], [...words.slice(1), ...args], { stdio: ['ignore', 'pipe', 'pipe'] });
    this.child.stdout.on('data', (d) => { this.out += d; });
    this.child.stderr.on('data', (d) => { this.err += d; });
    this.exit = new Promise((resolve) => {
      this.child.on('exit', (code, signal) => resolve({ code, signal }));
      this.child.on('error', (error) => resolve({ code: null, signal: null, error }));
    });
  }

  async waitForOutput(pattern, timeoutMs) {
    const deadline = Date.now() + timeoutMs;
    while (Date.now() < deadline) {
      const found = this.out.match(pattern);
      if (found) {
        return found;
      }
      if (this.child.exitCode !== null) {
        throw new Error(`${this.label} ended before it said ${pattern}:\n${this.err}`);
      }
      await sleep(50);
    }
    throw new Error(`${this.label} did not say ${pattern} in ${timeoutMs} ms:\n${this.out}${this.err}`);
  }

  async stop(timeoutMs) {
    if (this.child.exitCode !== null || this.child.signalCode !== null) {
      return this.exit;
    }
    this.child.kill('SIGTERM');
    const result = await Promise.race([this.exit, sleep(timeoutMs).then(() => 'timeout')]);
    if (result === 'timeout') {
      this.child.kill('SIGKILL');
      throw new Error(`${this.label} did not stop on SIGTERM in ${timeoutMs} ms`);
    }
    return result;
  }
}

/** The line of a credentials file for `user`, made by the program that makes them (least cost it takes). */
function credentialsLine(command, user, role, password) {
  const words = command.trim().split(/\s+/);
  const made = spawnSync(
    words[0],
    [...words.slice(1), '--user', user, '--role', role, '--iterations', '100000', '--stdin'],
    { input: `${password}\n`, encoding: 'utf8' },
  );
  if (made.status !== 0) {
    throw new Error(`webhmi-passwd failed (${made.status}): ${made.stderr}`);
  }
  return made.stdout.trim();
}

const failures = [];
const check = (ok, what) => {
  console.log(`  ${ok ? 'ok  ' : 'FAIL'} ${what}`);
  if (!ok) {
    failures.push(what);
  }
};

async function untilState(page, state, timeoutMs) {
  await page.waitForSelector(`.state-${state}`, { timeout: timeoutMs });
}

async function cycleCount(page) {
  const text = await page.locator('dl.values >> text=Control cycles').locator('..').innerText();
  const found = text.match(/([\d,]+)\s*$/);
  return found ? Number(found[1].replaceAll(',', '')) : NaN;
}

async function main() {
  const options = parseArguments(process.argv.slice(2));
  const wait = (ms) => ms * options.slow;
  const region = `/webhmi-e2e-${process.pid}`;

  const telemetryDoc = JSON.parse(fs.readFileSync(options.telemetry, 'utf8'));
  const spec = JSON.parse(fs.readFileSync(options.openapi, 'utf8'));
  const ajv = new Ajv({ strict: false, allErrors: true, validateFormats: false });
  ajv.addSchema({ $id: 'openapi', components: spec.components });
  const validators = {
    status: ajv.compile({ $ref: 'openapi#/components/schemas/Status' }),
    version: ajv.compile({ $ref: 'openapi#/components/schemas/Version' }),
    health: ajv.compile({ $ref: 'openapi#/components/schemas/Health' }),
  };
  ajv.addSchema({ $id: 'telemetry', components: telemetryDoc.components });
  const validateFrame = ajv.compile({ $ref: 'telemetry#/components/schemas/TelemetryFrame' });

  const startSimulator = () =>
    new Program('the RT simulator', options.rtSim, ['--name', region, '--duration-ms', '300000', '--quiet']);
  let simulator = startSimulator();
  const daemon = new Program('webhmid', options.daemon, ['--port', '0', '--region', region, '--static-dir', options.dist]);
  let browser;
  let secured; // the daemon of section 6, which is started late
  const cleanup = [];

  try {
    const [, port] = await daemon.waitForOutput(/listening on [^\n]*:(\d+)\n/, wait(60_000));
    const base = `http://127.0.0.1:${port}`;
    console.log(`webhmid on ${base}, region ${region}`);

    browser = await chromium.launch(
      process.env.WEBHMI_CHROME
        ? { executablePath: process.env.WEBHMI_CHROME, args: ['--no-sandbox'] }
        : { channel: 'chrome', args: ['--no-sandbox'] },
    );
    const page = await browser.newPage();
    const consoleErrors = [];
    page.on('console', (m) => { if (m.type() === 'error') consoleErrors.push(m.text()); });
    page.on('pageerror', (e) => consoleErrors.push(String(e)));
    const assets = [];
    page.on('response', (r) => {
      const url = new URL(r.url());
      if (r.status() >= 400) {
        consoleErrors.push(`${r.status()} for ${url.pathname}`); // the console only says "a resource"
      }
      if (!url.pathname.startsWith('/api/')) {
        assets.push({ path: url.pathname, status: r.status(), encoding: r.headers()['content-encoding'] });
      }
    });

    console.log('1. the page');
    await page.goto(`${base}/`);
    await untilState(page, 'ok', wait(60_000));
    check(assets.length >= 3 && assets.every((a) => a.status === 200), `the page and its files load (${assets.map((a) => a.path).join(', ')})`);
    check(assets.every((a) => a.encoding === 'gzip'), 'and come gzipped, from the precompressed files');

    console.log('2. the real-time side, running');
    check((await page.locator('[role=status]').first().innerText()).includes('Running'), 'the page says it is running');
    const first = await cycleCount(page);
    await sleep(wait(2500));
    const second = await cycleCount(page);
    check(Number.isFinite(first) && second > first, `the cycle counter advances (${first} then ${second})`);

    console.log('3. the contract');
    for (const [name, path] of [['status', 'api/v1/status'], ['version', 'api/v1/version'], ['health', 'api/v1/health']]) {
      const seen = await page.evaluate(async (p) => {
        const r = await fetch(p, { cache: 'no-store' });
        return { status: r.status, type: r.headers.get('content-type'), cache: r.headers.get('cache-control'), body: await r.json() };
      }, path);
      const valid = validators[name](seen.body);
      check(seen.status === 200 && valid, `${path} is 200 and valid against docs/api/openapi.json${valid ? '' : ` (${ajv.errorsText(validators[name].errors)})`}`);
      check(seen.type === 'application/json' && seen.cache === 'no-store', `${path} has the documented headers`);
    }

    console.log('4. the real-time process goes away, and comes back');
    const gone = await simulator.stop(wait(15_000));
    check(gone.code === 0, `the simulator stops on SIGTERM with status 0 (${JSON.stringify(gone)})`);
    await untilState(page, 'stale', wait(30_000));
    check(true, 'the page says the status is no longer updating');
    check((await page.evaluate(() => fetch('api/v1/health').then((r) => r.status))) === 200, 'the daemon is still up');

    simulator = startSimulator();
    await untilState(page, 'ok', wait(90_000));
    const after = await cycleCount(page);
    check(true, `a new process is found again by the running daemon (cycle counter ${after})`);

    console.log('5. the telemetry');
    await page.evaluate(() => { window.location.hash = '#/telemetry'; });
    await page.waitForSelector('[data-condition="receiving"]', { timeout: wait(60_000) });
    const cells = page.locator('table[aria-label="Signals"] tbody tr td.number');
    check((await cells.count()) >= 1, `the signals of the simulator are in the table (${await cells.count()})`);
    const before = await cells.first().innerText();
    await sleep(wait(1500));
    const afterValue = await cells.first().innerText();
    check(before !== afterValue, `and their values change (${before}, then ${afterValue})`);

    // What reaches a page is what the document says: a second connection, read from the page.
    const frames = await page.evaluate(
      () =>
        new Promise((resolve) => {
          const ws = new WebSocket(new URL('api/v1/telemetry', window.location.href).href.replace(/^http/, 'ws'));
          const got = [];
          ws.onmessage = (event) => {
            got.push(JSON.parse(event.data));
            if (got.length >= 5) {
              ws.close();
              resolve(got);
            }
          };
          setTimeout(() => resolve(got), 20_000);
        }),
    );
    check(frames.length >= 3, `frames reach the page (${frames.length})`);
    const invalid = frames.filter((f) => !validateFrame(f));
    check(invalid.length === 0, `and conform to docs/api/telemetry-websocket.json${invalid.length ? ` (${ajv.errorsText(validateFrame.errors)})` : ''}`);
    check(frames.every((f, i) => i === 0 || f.seq > frames[i - 1].seq), 'in order, none twice');

    const gone2 = await simulator.stop(wait(15_000));
    check(gone2.code === 0, 'the simulator stops again');
    await page.waitForSelector('[data-condition="paused"]', { timeout: wait(30_000) });
    check(true, 'the page says the stream is paused, and not that the connection is lost');
    check((await page.locator('table[aria-label="Signals"]').count()) === 1, 'with the last values still on the screen');
    simulator = startSimulator();
    await page.waitForSelector('[data-condition="receiving"]', { timeout: wait(90_000) });
    check(true, 'and when the real-time process is back, on the same connection, it follows it');

    console.log('6. who may do what (auth.mode password)');
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'webhmi-e2e-'));
    cleanup.push(() => fs.rmSync(dir, { recursive: true, force: true }));
    const credentials = path.join(dir, 'credentials');
    fs.writeFileSync(
      credentials,
      `${credentialsLine(options.passwd, 'ana', 'operator', 'ana-password-1')}\n${credentialsLine(options.passwd, 'bob', 'viewer', 'bob-password-1')}\n`,
      { mode: 0o600 },
    );
    const auditPath = path.join(dir, 'audit.log');
    const configPath = path.join(dir, 'webhmi.json');
    // Over plain HTTP on loopback: the cookie cannot be Secure, which is what the setting is for.
    fs.writeFileSync(configPath, JSON.stringify({ auth: { mode: 'password', credentials_file: credentials, cookie_secure: false }, audit: { path: auditPath } }));
    secured = new Program('webhmid (login)', options.daemon, ['--config', configPath, '--port', '0', '--region', region, '--static-dir', options.dist]);
    const [, securedPort] = await secured.waitForOutput(/listening on [^\n]*:(\d+)\n/, wait(60_000));
    const secureBase = `http://127.0.0.1:${securedPort}`;

    // What a browser would refuse to run or load shows as a violation; a page that works under the
    // policy has none. The 401 that asking "who am I" gets is expected and is not an error.
    const watch = async (context) => {
      const page = await context.newPage();
      const problems = [];
      await page.addInitScript(() => {
        window.__violations = [];
        document.addEventListener('securitypolicyviolation', (e) => window.__violations.push(`${e.violatedDirective} ${e.blockedURI}`));
      });
      page.on('console', (m) => { if (m.type() === 'error' && !/status of 40[13]/.test(m.text())) problems.push(m.text()); });
      page.on('pageerror', (e) => problems.push(String(e)));
      return { page, problems };
    };
    const signIn = async (page, user, password) => {
      await page.getByLabel('User').fill(user);
      await page.getByLabel('Password').fill(password);
      await page.getByRole('button', { name: 'Sign in' }).click();
    };

    const operatorContext = await browser.newContext();
    const { page: operator, problems: operatorProblems } = await watch(operatorContext);
    const first_response = await operator.goto(`${secureBase}/`);
    await operator.getByRole('form', { name: 'Sign in' }).waitFor({ timeout: wait(30_000) });
    check((await operator.getByRole('navigation').count()) === 0, 'a page that is not signed in shows the form and no view');
    const policy = first_response.headers()['content-security-policy'] ?? '';
    check(policy.includes("default-src 'none'") && policy.includes("script-src 'self'"), 'the page comes with a Content-Security-Policy that allows only its own files');
    check(first_response.headers()['x-frame-options'] === 'DENY', 'and cannot be framed');
    const anonymous = await operator.evaluate(async () => ({
      status: (await fetch('api/v1/status')).status,
      health: (await fetch('api/v1/health')).status,
    }));
    check(anonymous.status === 401 && anonymous.health === 200, 'without a session the API answers 401, but for the health check');

    await signIn(operator, 'ana', 'wrong-password');
    await operator.getByRole('alert').waitFor({ timeout: wait(30_000) });
    check((await operator.getByRole('alert').innerText()) === 'Wrong user or password.', 'a wrong password is refused, and the form is still there');
    await signIn(operator, 'ana', 'ana-password-1');
    await untilState(operator, 'ok', wait(60_000));
    check((await operator.locator('.who').innerText()).startsWith('ana (operator)'), 'the operator signs in, and the page says who is signed in');

    await operator.evaluate(() => { window.location.hash = '#/control'; });
    await operator.getByRole('button', { name: 'calibrate (2)' }).click();
    await operator.getByRole('alertdialog').waitFor();
    check((await operator.getByRole('alertdialog').innerText()).includes('calibrate (2)'), 'a command asks before it is sent');
    await operator.getByRole('button', { name: 'Confirm' }).click();
    await operator.getByText(/Queued as command/).waitFor({ timeout: wait(30_000) });
    await operator.waitForFunction(
      () => document.querySelector('dl[aria-label="What the commands act on"]')?.textContent?.includes('calibrate (2)'),
      undefined,
      { timeout: wait(30_000) },
    );
    check(true, 'the command is queued, and the real-time side carries it out: its mode on the page is the one that was chosen');

    const viewerContext = await browser.newContext();
    const { page: viewer, problems: viewerProblems } = await watch(viewerContext);
    await viewer.goto(`${secureBase}/#/control`);
    await viewer.getByRole('form', { name: 'Sign in' }).waitFor({ timeout: wait(30_000) });
    await signIn(viewer, 'bob', 'bob-password-1');
    await viewer.getByText('Your account can read, but not send commands.').waitFor({ timeout: wait(30_000) });
    check((await viewer.locator('main button').count()) === 0, 'a viewer sees the state and no controls');
    const refused = await viewer.evaluate(async () => (await fetch('api/v1/commands', {
      method: 'POST', headers: { 'Content-Type': 'application/json' }, body: '{"type":"nop"}',
    })).status);
    check(refused === 403, 'and its command, sent by hand, is refused (403)');

    await operator.getByRole('button', { name: 'Sign out' }).click();
    await operator.getByRole('form', { name: 'Sign in' }).waitFor({ timeout: wait(30_000) });
    await operator.reload();
    await operator.getByRole('form', { name: 'Sign in' }).waitFor({ timeout: wait(30_000) });
    check(true, 'signing out brings the form back, and a reload does not bring the session back');

    // The session of the viewer ended with the one of the operator? No: each has its own.
    check((await viewer.locator('.who').innerText()).startsWith('bob (viewer)'), 'and another session is not affected');

    const violations = [...(await operator.evaluate(() => window.__violations)), ...(await viewer.evaluate(() => window.__violations))];
    check(violations.length === 0, `the browser reports no violation of the Content-Security-Policy${violations.length ? `: ${violations.join(' | ')}` : ''}`);
    const problems2 = [...operatorProblems, ...viewerProblems];
    check(problems2.length === 0, `and no error in the console${problems2.length ? `: ${problems2.join(' | ')}` : ''}`);

    const stoppedSecured = await secured.stop(wait(15_000));
    check(stoppedSecured.code === 0, 'the daemon stops, and writes what it had of the record before');
    const audit = fs.readFileSync(auditPath, 'utf8').trim().split('\n').map((line) => JSON.parse(line));
    const commands = audit.filter((line) => line.type === 'command');
    check(
      commands.length === 1 && commands[0].user === 'ana' && commands[0].cmd === 'set_mode' && commands[0].arg === 2 && commands[0].result === 'queued',
      `the audit log has the command: ${JSON.stringify(commands)}`,
    );
    const requests = audit.filter((line) => line.type === 'request');
    check(
      requests.some((r) => r.path === '/api/v1/auth/login' && r.status === 401 && r.user === '') &&
        requests.some((r) => r.path === '/api/v1/auth/login' && r.status === 200 && r.user === 'ana') &&
        requests.some((r) => r.path === '/api/v1/commands' && r.status === 403 && r.user === 'bob'),
      'and who was refused, who signed in and who was not allowed what',
    );
    check(!fs.readFileSync(auditPath, 'utf8').includes('password-1'), 'and none of what was typed');

    console.log('7. stopping');
    check(consoleErrors.length === 0, `no error in the browser's console${consoleErrors.length ? `: ${consoleErrors.join(' | ')}` : ''}`);
    const stopped = await daemon.stop(wait(15_000));
    check(stopped.code === 0, `webhmid stops on SIGTERM with status 0 (${JSON.stringify(stopped)})`);
  } finally {
    await browser?.close();
    for (const program of [simulator, daemon, secured]) {
      if (program !== undefined && program.child.exitCode === null && program.child.signalCode === null) {
        program.child.kill('SIGKILL');
      }
    }
    cleanup.forEach((undo) => undo());
  }
}

try {
  await main();
} catch (error) {
  console.error(`e2e: ${error.message}`);
  process.exit(2);
}
if (failures.length > 0) {
  console.error(`\n${failures.length} check(s) failed`);
  process.exit(1);
}
console.log('\nall checks passed');
