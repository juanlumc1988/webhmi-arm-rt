# ADR-0003: Front end: Preact, Vite and TypeScript, within 50 KB

- Status: accepted
- Date: 2026-12-01
- Decides: D5 of [`docs/roadmap.md`](../roadmap.md)

## Context

The front end is a static web project served from the device by the daemon
(section 2 of the scope): Node is for building and testing it, in CI and on a
developer's machine, and is never on the device. What the device pays for is the
flash the files take, the bytes sent over what may be a slow link, and the CPU of
the browser that runs them, which on an HMI may itself be a small panel.

The roadmap asked for the choice to be made against a **size budget in compressed
kilobytes**, so the criterion has to be measured and has to be checked by CI, not
believed. What the front end has to do is modest today (a live status view and a
view of what is running) and will grow: a configuration view, and live telemetry
over WebSocket with a chart (E4).

## Measurement

The same page built with three approaches: it polls `/api/v1/status` every second
and shows what comes back. Vite 6.4.6, production build, gzip as Vite reports it
for the whole of the JavaScript (no CSS, no other asset) and the HTML:

| Approach | JavaScript, gzip | Whole page, gzip |
|---|---|---|
| Vanilla TypeScript, no framework | 0.54 KB | 0.70 KB |
| Preact 10.29.8 (`preact`, `preact/hooks`) | 5.91 KB | 6.07 KB |
| React 18.3.1 (`react`, `react-dom`) | 46.21 KB | 46.37 KB |

(The figures are for a page that does almost nothing; they are the cost of the
approach, not of the application, which adds its own code on top of each.)

## Decision

- **Preact 10, built with Vite, written in TypeScript.** Components and reactive
  state for the views that are coming, at a cost of about 6 KB, and an API
  (hooks, JSX) that is React's, so that what is known about React applies.
- **A budget of 50 KB gzip for the initial load**: the HTML, the JavaScript and
  the CSS together, as sent. `web/scripts/check-size.mjs` measures it on the build
  and CI fails above it. Fonts are the system's and images are not used, so
  nothing else is in the initial load. A WebSocket, a view that is opened later
  and a chart library that is loaded lazily are not in it, but they are measured
  and written down when they arrive.
- **Vite 7, TypeScript 5.9, Vitest 3 (5 since the amendment below)**, the versions pinned by `package-lock.json`,
  which is committed, and installed in CI with `npm ci`, which fails if the
  lockfile and `package.json` disagree. The Node version is pinned (22, the
  current LTS). The build output goes to `web/dist/`.
- **The types of the API are not generated.** The OpenAPI document
  (`docs/api/openapi.json`) is the contract; the front end has the few types it
  needs written by hand and a strict check at the boundary that refuses a response
  that is not what the contract says. The development mock is held to the same
  document by its tests, so the three (server, mock, front end) cannot disagree
  without a test failing.

## Consequences

- React alone would use 92% of the budget before the application had a line, which
  is why it lost; the budget is what makes this a measurement and not a taste.
- The build needs Node and the npm registry, in CI and for whoever changes the
  front end; the device and the C++ build need neither. A change to the C++ code
  does not rebuild the front end.
- Third-party code in the front end is a small, fixed set of development
  dependencies and one runtime dependency (Preact, MIT). Each new one has to be
  paid for in the budget, which is the point of having it.
- If a chart library is needed (E4) it competes for the 50 KB: a small one (about
  20 KB) fits; a large one does not, and then the budget or the choice is revisited
  in a new ADR rather than the check being loosened.
- Preact 11 exists; this decision is for 10, which is the line the tooling and the
  testing library are settled on. Moving is a new ADR with new measurements.

## Alternatives considered

**No framework.** The smallest by far, and with two views it would be enough. It
was not chosen because the views are about to be forms and live data, where
hand-written DOM updates are the first thing to go wrong and the code to be read
by whoever comes next; a 5 KB component model is a better price for that than
the code it saves.

**React with Vite.** The best known and with the most ecosystem, at eight times
the size of the alternative and the CPU cost on the client that goes with it. The
budget excludes it; the API of Preact is close enough that nothing of what is
known about React is lost.

**A compile-time framework (Svelte, Solid).** Small output and no runtime to
speak of, at the price of a compiler that is a larger and newer dependency than
Preact and of a syntax that fewer people who will maintain this know. Not
measured, because the question was answered without it.

## Amendment, 2026-12-01: Vitest 5 and happy-dom 21

The decision above chose Vitest 3 as the settled line. `npm audit` then reported four
advisories in the development tools, two of them critical: a prototype-pollution gadget in
Vitest's worker pool (`tinypool`) that leads to code execution, a path traversal and a code
injection in `@vitest/mocker`, and, in happy-dom 20, code execution through an import alias and
server-side request forgery when parsing untrusted HTML. The fixes exist only in Vitest 5.1 and
happy-dom 21.0.4, so those are what `package.json` now pins: the audit reports 0, the 183 tests
and the type check pass unchanged, and Vite stays at 7.3.8.

These tools only ever run our own tests and pages, never untrusted input, and none of them
reaches the device or the browser, so the exposure was low; a development tool with a known
critical advisory and a fix that costs one major version is still not worth keeping. The rest
of the decision stands (Preact 10, Vite 7, TypeScript 5.9, the 50 KB budget). CI does not run
`npm audit`, so this is looked at when the dependencies are.
