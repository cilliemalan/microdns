# microdns

A DNS server in C++23. All logic lives in `libmicrodns` (`lib/`) so it is testable; `src/main.cpp` stays a thin entry point.

## Build and test

```sh
cmake --preset debug && cmake --build --preset debug
./build/debug/microdns_tests
./build/debug/microdns_integration_tests
pnpm --dir client test
```

- Run tests by executing the test binaries directly; the project has no ctest integration.
- Two GoogleTest executables, both defined in `test/CMakeLists.txt`:
  - `microdns_tests`: unit tests. New files go in `test/` and are added to this target.
  - `microdns_integration_tests`: end-to-end tests that start a server in-process and talk to it over sockets. New files go in `test/integration/` and are added to this target.
- Binaries land in the root of the build directory (`build/<preset>/`).
- Verify the shipping build with `docker build -t microdns .`: it compiles on Alpine, links statically against musl, and runs both test executables and the client tests.
- The build needs Node.js and pnpm: CMake runs `pnpm install --frozen-lockfile` and `pnpm build` in `client/` (see `cmake/ClientAssets.cmake`).

## Client

The web UI in `client/` is vanilla TypeScript on Vite, using ui-sdk web components (`@ui-sdk/web`, `@ui-sdk/core`).

- Before using ui-sdk, follow the ui-sdk skill if it's installed, and read `client/node_modules/@ui-sdk/web/docs/llms.txt`. To build a new component, also search `client/node_modules/@ui-sdk/web/docs/core.md` by heading, and read `rendering.md` next to it.
- Use pnpm, never npm or yarn. `cd client && pnpm build` type-checks (`tsc`) and bundles; `pnpm dev` serves it with hot reload and proxies the API paths to `http://localhost:8080` (override with `MICRODNS_API`).
- `pnpm test` runs Vitest in jsdom: `src/*.test.ts`, with the jsdom stubs in `src/test/setup.ts` and a fake microdns API in `src/test/server.ts`. Query by role and accessible name, and `await settle()` from `@ui-sdk/core/testing` before querying freshly rendered ui-sdk parts: labels and ARIA arrive a moment after they connect. `src/agent.test.ts` drives the page through `createAgent`, so every new control must be a named ui-sdk part.
- The bundle is embedded in the `microdns` executable, not in `libmicrodns`: `cmake/EmbedFiles.cmake` turns the built files into a `StaticFile` table (`src/client_assets.hpp`), and `Api` serves it without the API key. Tests inject a fake table, so they never depend on the client build.
- Vite puts content-hashed files under `/assets/`, which the server caches as immutable; everything else is `no-cache`. A new API path must not start with `/assets/` or match a file in `client/public/`.
- Layout of `client/src`: `app.ts` is the shell (key form, view tabs, routing), `header.ts` polls `/healthz`, `router.ts` parses `#/<view>?<filters>`, `poll.ts` is the polling helper that pauses in hidden tabs, and `views.ts` maps each route to a view function that renders into its tab panel and returns a stop function. Views report a 401 through `context.unauthorized()` and show other failures in place with `showError` (`error.ts`). `api.ts` holds the API types and one function per endpoint; it adds the stored key, throws `Unauthorized` on a 401 and `HttpError` (with the server's message in `detail`) on other failures. `select.ts` fills a ui-select's items, for selectors whose options change at runtime. `records.ts`, `cache.ts`, `queries.ts` and `zones.ts` are the views; the records view lists faults in the same table. `faults.ts` holds the add/edit fault dialog and the fault labels. `record-dialog.ts` is the add/edit record dialog and `confirm.ts` the confirmation dialog for deletes; these and the fault dialog are attached to the page only while open, so their field labels ("Record name") never make a view's own labels ("Name") ambiguous to `createAgent`.
- Routing inside the page uses the URL hash (`#/records`), so the server needs no catch-all route.
- The Docker build compiles the client in a `node:24-alpine` stage and passes its `dist` in through `-DMICRODNS_CLIENT_DIST`.

## Toolchain constraints

- Two compilers build this code: host GCC 13 (glibc) and Alpine's GCC (musl). Write C++23 that GCC 13 supports, e.g. `<iostream>`/`std::format` in place of `<print>`.
- Static linking (`MICRODNS_STATIC=ON`) happens only in the Docker build; host builds link dynamically.
- The runtime image is `FROM scratch`, running as uid/gid 65534: the binary gets no shell, no `/etc` files (`resolv.conf`, `passwd`, `hosts`), no CA certificates, and no shared libraries. Code that needs any of these must embed or configure it explicitly.
