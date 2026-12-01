# web: the front end

Preact + Vite + TypeScript, within a budget of 50 KB gzip for the initial load
([ADR-0003](../docs/adr/0003-front-end-framework-and-size-budget.md)). It is built
here into static files, which `webhmid` serves (`--static-dir web/dist`); **Node is for
building and testing, and is never on the device.**

```sh
cd web
npm ci                # exactly what package-lock.json says; fails if it and package.json disagree
npm run mock          # the API without the device, on http://127.0.0.1:8081
npm run dev           # the front end with hot reload, /api sent to the mock
npm run verify        # typecheck, tests, build and the size budget: what CI runs
```

Node 22 (`.nvmrc`). `npm run dev` sends `/api` to the mock; to develop against a real
daemon, `WEBHMI_API=http://board:8080 npm run dev`.

## The mock

`mock/server.mjs` is the API of `webhmid` faked, so the front end can be built and tested
without the device or the real-time process. The four states of the real-time side
(`ok`, `stale`, `waiting`, `disconnected`) are scenarios you choose, so each can be looked
at:

```sh
npm run mock -- --scenario stale
curl -X POST localhost:8081/__mock/scenario -d '{"scenario":"cycle"}'   # each state in turn
```

It speaks the contract of [`docs/api/openapi.json`](../docs/api/openapi.json) and nothing
else: its tests validate every response against that document, the same one the daemon is
held to by the C++ contract test, so the server, the mock and the front end cannot
disagree without a test failing. `/__mock/*` is a convenience of the mock and not part of
the API.

## The size budget

`npm run check-size` measures the initial load of `dist/` (the HTML and every script and
stylesheet it names, gzipped as they are sent) against `size-budget.json`. CI runs it on
every build. Raising the budget needs a new ADR, not an edit.
