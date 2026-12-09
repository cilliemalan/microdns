# microdns v3 implementation plan

Work through the phases in order. Each step is small enough for one commit and is test-first. Section references (§) point to [v3-spec.md](v3-spec.md). After each phase, run `cmake --build --preset debug && ./build/debug/microdns_tests && ./build/debug/microdns_integration_tests && pnpm --dir client test`.

## Phase 1: Updating one record (§2.1)

- [x] Repository: update one row by id in a transaction.
- [x] Index: swap one record under one exclusive lock.
- [x] Store: `update(id, record)` with the name/type check, the duplicate check and the CNAME rules checked against the result.
- [x] API: `PUT /records/{id}`, with 400, 404 and 409.
- [x] Integration test: queries during an update never see the record set without the record.

## Phase 2: Cache core (§3.1)

- [x] `Cache` keyed by name (normalised as the query log does) and type, driven by a clock so it runs in unit tests: store, look up, expire; a store replaces an existing key.
- [x] Classification: negative is NXDOMAIN, or NOERROR with no answer of the query type after following CNAMEs; everything else that is NOERROR is positive.
- [x] Lifetime rules: lowest answer TTL for positive answers; for negative ones the lowest of the answer TTLs, the SOA TTL and MINIMUM; the cap; nothing cached at 0, for a negative answer without an SOA, or over 8192 bytes.
- [x] Size limit with least-recently-used eviction; listing does not count as a use.
- [x] Serving: TTLs reduced by elapsed seconds and clamped to `remaining`, the client's ID and question, RD copied, RA=1, AA=0, AD=0, CD=0, OPT rebuilt, truncation to the client's limit.
- [x] `MICRODNS_CACHE_SIZE` (0–1000000) and `MICRODNS_CACHE_MAX_TTL` (1–86400) parsing and validation; startup log shows both.

## Phase 3: Cache on the DNS thread (§3.2, §3.5, §3.6)

- [x] Look up before forwarding; store eligible upstream replies after the TCP retry.
- [x] DO, CD and ANY queries bypass the cache.
- [x] CNAME completion uses the cache for the target.
- [x] Query log and stdout `source=cached`.
- [x] Lock shared with the HTTP thread, held only to copy or change entries.
- [x] Generation counter (§3.6): read before the answer logic; a reply is stored only if it is unchanged.
- [x] Integration tests with an in-process upstream: a repeat query does not reach the upstream; expiry; DO, CD and ANY bypass; `cached` in the query log.

## Phase 4: Shadowed answers (§3.3)

- [x] Drop cached answers at the name of an added or replaced record, for every type.
- [x] Drop names below the parent of a new wildcard record, and ancestors that became empty non-terminals.
- [x] Drop names at or below a new zone.
- [x] Every record add or replace and every zone add increments the generation, even when nothing is dropped; deletes do not.
- [x] Unit test for each case, and for a reply arriving after a purge during its forward.
- [x] Integration test: after adding a record at a cached name, the query is answered locally and the upstream is not asked.

## Phase 5: Cache API and health (§3.4, §4)

- [x] JSON for a cached answer: supported types as `/records` fields when those can express the data, everything else as RFC 3597 hex.
- [x] `GET /cache` and `DELETE /cache` with `name` and `type` filters; 404 when disabled.
- [x] `GET /healthz` gains `started`, `upstreams`, `cache_size` and `query_log_size`, also on 503.
- [x] Integration tests for the cache API and the health fields, including that adding a record stops the cached answer being listed.

## Phase 6: Web UI shell (§7.1)

- [x] Fake API in `client/src/test/server.ts`: cache endpoints, `PUT /records/{id}`, the health fields including `started`.
- [x] Hash router with `#/records`, `#/cache`, `#/queries`, `#/zones`, filters in the route, and a navigation bar.
- [x] Header: health, upstreams, cache and query log state, "Forget API key"; refreshed every 5 s; a changed `started` resets the query log and refetches the view.
- [x] Key form before any view, and on any 401; per-view error with retry.
- [x] Polling helper that pauses while the tab is hidden. Remove the Overview panel.

## Phase 7: Records and zones views (§7.2, §7.5)

- [x] Records table with per-type formatting, sorting and the three filters.
- [x] 2-second refresh that leaves a row being edited or deleted alone.
- [x] Add/edit dialog with per-type fields and inline server errors; a 404 on edit says the record is gone.
- [x] Row delete, delete owner's records and delete all, each confirmed.
- [x] Zones view: list, add, delete API zones; config zones read-only.
- [x] Agent tests for adding, editing and deleting a record, and for adding a zone. (The record tests are in `records.test.ts`, the zone tests in `zones.test.ts`.)

## Phase 8: Query log and cache views (§7.3, §7.4)

- [x] Query log table, newest first, polling `after=<seq>`, capped at 1000 rows; pause; filters; click a name to filter.
- [x] "Add record…" on non-local rows opens the add dialog with the name, and the type when supported; "Clear log" confirmed; disabled state.
- [x] Cache table with a per-second TTL countdown, 5-second refresh, filters, and at most 500 rows shown with a "Showing 500 of N" note.
- [x] Evict; "Flush cache" of the whole cache, confirmed with the total count; Make local, confirmed with the records it adds; disabled states for no cache and no upstream.
- [x] Agent tests for Make local and for adding a record from the query log. (The Make local one is in `cache.test.ts`, the query log one in `queries.test.ts`.)

## Phase 9: Shipping

- [x] README: the cache, the cache API, `PUT /records/{id}`, the health fields, the new variables and the web UI's views.
- [x] CLAUDE.md: anything new about the client's structure.
- [x] `docker build -t microdns .` passes.
- [x] Manual smoke test in a browser against the container with a real upstream; bump the project version to 3.0.0. (2026-12-09, `MICRODNS_UPSTREAM=1.1.1.1,8.8.8.8`, `MICRODNS_ZONES=example.test`, `MICRODNS_API_KEY` set, driven with Playwright: startup log shows 3.0.0 and the cache settings; a repeat query is `source=cached` over UDP and TCP with AD=0; zone NXDOMAIN is local; `/healthz` has the new fields; key form after the 401; header shows upstreams, cache and query log; cache view lists the answer with a counting-down TTL; Make local confirms the 2 records, empties the cache and the name is then answered locally with AA; query log shows forwarded/cached/local rows and Add record… pre-fills the name and type and the new record is served; editing a record in the records view takes effect; zones view shows the config zone read-only.)
- [ ] Release `v3.0.0` (done by the maintainer).
