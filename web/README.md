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
npm run verify        # typecheck, tests, build, precompression and the size budget: what CI runs
npm run package       # build, and a .gz beside each text file: what is deployed
```

Node 22 (`.nvmrc`). `npm run dev` sends `/api` to the mock; to develop against a real
daemon, `WEBHMI_API=http://board:8080 npm run dev`.

## The views

* **Status** (`#/status`, the first): the state of the real-time side (`Running`, `Not
  updating`, `Waiting for the first status`, `Real-time side not found`, each with a
  symbol and words, never colour alone), how old the last status is, its values, and the
  telemetry queue. It asks once a second.
* **Telemetry** (`#/telemetry`): the latest value of each signal the real-time side
  produces, with a line of its last values, over the WebSocket of the daemon
  ([`docs/api/telemetry-websocket.md`](../docs/api/telemetry-websocket.md)). It says which
  of `Receiving`, `Paused` (nothing has arrived for a few seconds: the real-time side
  stopped or produces nothing, and the last values stay, marked as not current), `Nothing
  arrives`, `Connecting`, `Connection lost` (with the seconds to the next attempt) or
  `Cannot follow the daemon` (the daemon refused what this page says: no more attempts) it
  is, and counts what reached it, what it missed (the jump in the numbering of the frames)
  and what the real-time side dropped. It comes back when the connection ends, with a delay
  that doubles from a second to half a minute, and the whole of it after a "try again later";
  it replaces a connection that does not answer its ping; it closes the connection while the
  page is hidden; and it draws at most four times a second whatever the rate of the stream.
* **System** (`#/system`): what is running (program, API and bridge versions).

When the daemon itself does not answer, that is said apart from the state of the
real-time side (the first is the web side, the second the other process), and the last
values stay on screen marked as not current. Nothing is asked while the page is hidden.
Everything that comes from the daemon is checked against the contract at the boundary
(`src/api/parse.ts`) before any of it is shown.

There is no configuration view yet: it needs an endpoint to show and change the
configuration, which does not exist (E3.4), and a view over an invented one would be
fiction. It comes with the endpoint.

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

It serves the telemetry WebSocket too (`/api/v1/telemetry`, with no library: as much of RFC
6455 as the page needs): ten frames a second while the scenario is `ok`, none in the others
(which is what a paused stream is), a pong for a ping. Its frames are validated against
[`docs/api/telemetry-websocket.json`](../docs/api/telemetry-websocket.json), the document the
daemon's are held to.

## Packaging

`npm run package` builds `dist/` and writes a `.gz` (level 9) beside each text file. That
directory is what `webhmid` serves, read once at start:

```sh
webhmid --static-dir web/dist
```

It sends the `.gz` to a browser that accepts gzip and the file to one that does not, so
nothing is compressed on the board. It is a directory of files and not embedded in the
binary ([ADR-0004](../docs/adr/0004-front-end-delivery.md)).

## End to end

`e2e/smoke.mjs` is the "done when" of milestone M2 as a program, from the real parts and
none of them faked: the RT simulator and `webhmid` as processes, the front end served
gzipped, and a real browser. It checks that the page loads without an error in the
console, that it shows the real-time side running and its cycle counter advancing, that
what the daemon answers to the page validates against `docs/api/openapi.json`, and that
when the real-time process goes away the page says so and when it comes back, as a new
process, follows it. The programs are given as commands, so it runs on the host and under
QEMU (CI runs both):

```sh
npm run package
npm run e2e -- --daemon ../build/webhmid --rt-sim ../build/webhmi-rt-sim
npm run e2e -- --slow 4 \
    --daemon "qemu-arm -L /usr/arm-linux-gnueabihf ../build-armv7/webhmid" \
    --rt-sim "qemu-arm -L /usr/arm-linux-gnueabihf ../build-armv7/webhmi-rt-sim"
```

The browser is the system's Chrome; `WEBHMI_CHROME=/path/to/chrome` names another.

## The size budget

`npm run check-size` measures the initial load of `dist/` (the HTML and every script and
stylesheet it names, gzipped as they are sent) against `size-budget.json`. CI runs it on
every build. Raising the budget needs a new ADR, not an edit.
