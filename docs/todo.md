# microdns v1 implementation plan

Work through the phases in order. Each step is small enough for one commit and is test-first: write the failing test, make it pass, then refactor. Section references (§) point to [v1-spec.md](v1-spec.md). After each phase, run `cmake --build --preset debug && ./build/debug/microdns_tests` (and, from phase 7 on, `./build/debug/microdns_integration_tests`).

## Phase 0: Project groundwork

- [x] Remove the placeholder `greeting.hpp`, `greeting.cpp` and `greeting_test.cpp`. Make `src/main.cpp` an empty `main` returning 0, so the build stays green.
- [x] Add nlohmann/json via FetchContent, pinned to the latest release tag, and link it to `libmicrodns`.
- [x] Add the SQLite amalgamation via FetchContent (release zip URL plus `URL_HASH`) as a static C library target. Compile it with `SQLITE_THREADSAFE=1`, `SQLITE_OMIT_LOAD_EXTENSION` and `SQLITE_DEFAULT_FOREIGN_KEYS=1`, and link it to `libmicrodns`.
- [x] Add uSockets and uWebSockets via FetchContent, pinned to matching release tags. Build uSockets' C sources as a static library target with `LIBUS_NO_SSL`, and use uWebSockets headers with `UWS_NO_ZLIB`. Link both to `libmicrodns`. Confirm the flag names against the pinned versions.
- [x] Add `project(... LANGUAGES C CXX)`, since SQLite and uSockets are C.
- [x] Add a smoke test per dependency (parse a JSON string; open `:memory:` SQLite and run `SELECT 1`; construct a `uWS::App`) to prove the dependencies link.
  - [x] nlohmann/json and SQLite (`test/dependencies_test.cpp`).
  - [x] uWebSockets.
- [x] Create the `test/integration/` directory and a `microdns_integration_tests` target (GoogleTest) with one trivial test.
- [x] Update the Dockerfile to run `./build/microdns_integration_tests` after the unit tests. Verify with `docker build -t microdns .` (static musl link with all three dependencies).
- [x] Update `CLAUDE.md` and `README.md` to describe the second test executable.

## Phase 1: Names (§2)

- [x] `DomainName` value type: parse from API text, normalise (lowercase, strip trailing dot), and validate labels (1–63 bytes, allowed characters) and total length (≤ 253). Reject the root name. Errors carry a human-readable message.
- [x] Wildcard handling: `*` only as the entire leftmost label; `is_wildcard()`; a parse mode that forbids wildcards (for CNAME targets and MX exchanges).
- [x] The special `.` (null MX) accepted only in a dedicated parse path for the MX exchange.
- [x] Ancestor helpers: label iteration, `parent()`, and "is descendant of", used by the resolver.

## Phase 2: Record model and JSON (§3)

- [x] `RecordType` enum (A, AAAA, CNAME, TXT, MX), case-insensitive parse, uppercase format, and the DNS numeric type codes.
- [x] Type-specific data types: IPv4 address, IPv6 address (parse any form with `inet_pton`, format canonically with `inet_ntop`), CNAME target, MX (preference + exchange), TXT (text ≤ 4096 bytes).
- [x] `Record`: id, name, type, ttl (0–2147483647, default 0), optional owner (1–255 characters), data.
- [x] Equality for duplicate detection: owner, name, type and data, ignoring TTL and id.
- [x] JSON → `Record` validation: exactly the fields for the type; reject missing, extra or wrongly typed fields with a clear message; treat `null` owner as no owner.
- [x] `Record` → JSON: lowercase names, uppercase type, omit `owner` when absent, canonical IPv6, joined TXT.

## Phase 3: DNS wire format (§4.2, §4.4)

- [x] Byte reader and writer helpers (big-endian u16/u32, bounds-checked).
- [x] Header encode/decode (ID, flags, opcode, RCODE, section counts).
- [x] Name decoding with compression pointers; reject pointer loops, forward-pointer abuse, and over-long names or labels.
- [x] Name encoding with compression (map of name suffix → offset).
- [x] Question decode/encode, unknown types and classes kept as raw numbers.
- [x] RDATA encoding for A, AAAA, CNAME, MX and TXT (TXT split into 255-byte character strings).
- [x] OPT record: parse from the additional section (UDP size, version, extended RCODE bits) and encode the response OPT (version 0, payload 1232); detect more than one OPT.
- [x] `parse_query(bytes)` → parsed query, or "drop" (under 12 bytes or QR set), or a FORMERR result that carries the ID (and question if parsed).
- [x] `encode_response(response, size_limit)` with truncation: if over the limit, set TC, keep the question, empty the answer section.
- [x] Extended-RCODE support for BADVERS (upper bits in OPT).

## Phase 4: In-memory index and answer logic (§3.2–3.3, §4.3)

- [ ] `RecordIndex`: records by id, plus a lookup by name → type → records. Tracks which names have descendants with records, for empty non-terminals and the closest encloser.
- [ ] Index mutations: insert, remove by id, remove matching filters, remove all, plus listing by filters (name, type, owner). All under a `std::shared_mutex` (exclusive for writes, shared for reads).
- [ ] Duplicate lookup: find an existing record with the same owner, name, type and data.
- [ ] CNAME conflict checks: a CNAME next to another type → conflict; a CNAME with a different target → conflict. Check a batch against the index and against itself.
- [ ] Answer logic as a pure function over a read-locked index: exact match, empty non-terminal → NODATA, wildcard through the closest encloser, answers named after the query, NXDOMAIN.
- [ ] CNAME chasing: append the chain, follow local targets, up to 8 CNAMEs; a loop or more hops → SERVFAIL; RCODE taken from the final target.
- [ ] Type selection: the matching record set, ANY returns every record at the matched name, unstored types get NODATA or NXDOMAIN.
- [ ] Answer shaping: drop duplicate data across owners, and apply the lowest TTL in the set to every record.
- [ ] Full query pipeline: parsed query → REFUSED for non-QUERY opcodes and non-IN classes, BADVERS for EDNS version > 0, otherwise answer logic → encoded response with flags (QR, AA, RD copied, RA=0) and OPT when the query had one.

## Phase 5: Persistence and the record store (§7, ADR 0001)

- [ ] `RecordRepository` on SQLite: open a path or `:memory:`, set `PRAGMA user_version = 1` on a new database and refuse unknown versions, and use WAL mode for file databases.
- [ ] Schema: `records(id INTEGER PRIMARY KEY, owner TEXT NULL, name TEXT NOT NULL, type TEXT NOT NULL, ttl INTEGER NOT NULL, data TEXT NOT NULL)`, where `data` is the canonical text of the type-specific fields. Unique index on `(ifnull(owner, ''), name, type, data)`. Expose the id as a decimal string in the API.
- [ ] Repository operations: insert a batch in one transaction (returning ids), delete by id, delete by filters, delete all (returning counts), and load all.
- [ ] `RecordStore` façade (write-through): validate → check duplicates and CNAME conflicts → commit to SQLite → apply to the index. A failed commit leaves the index untouched. Arrays are all-or-nothing, and duplicates return the existing record.
- [ ] Startup load: rebuild the index from the repository; ids are stable across a reopen (test with a temporary file).

## Phase 6: HTTP API (§5)

- [ ] Transport-independent API layer: `ApiRequest` (method, path, query string, headers, body) → `ApiResponse` (status, headers, JSON body), so it can be unit-tested without sockets.
- [ ] Auth check: constant-time comparison; 401 with `WWW-Authenticate: Bearer`; `/healthz` exempt; no key configured → open.
- [ ] Routing: 404 for unknown paths, 405 for wrong methods, 413 for bodies over 1 MiB, `{"error": ...}` bodies.
- [ ] `POST /records`: single object or array, 201 with records in input order, 400 for validation errors, 409 for conflicts.
- [ ] `GET /records` with filters, and `GET /records/{id}` (404 when unknown).
- [ ] `DELETE /records/{id}` → 204 or 404.
- [ ] `DELETE /records` with filters or `all=true`: 400 when there are no filters, or when `all` is combined with filters, or when the type is invalid; 200 `{"deleted": n}`.
- [ ] `GET /healthz` → `{"status": "ok"}`.
- [ ] uWebSockets adapter: collect request bodies (enforcing the 1 MiB cap), turn each into an `ApiRequest`, and write the `ApiResponse` back. Listen on the configured address and port; report the bound port (supports port 0).

## Phase 7: DNS server and process wiring (§4.1, §4.5, §6, §8)

- [ ] `Config::from_env(getter)`: parse every variable from §6 through an injectable getter, so it can be unit-tested; ports 0–65535; `MICRODNS_BIND` an IPv4 or IPv6 literal; empty API key counts as unset; errors name the variable.
- [ ] Socket setup: UDP and TCP on the bind address and port; `::` with `IPV6_V6ONLY=0` for dual-stack; `SO_REUSEADDR` on TCP; report the bound port (supports 0).
- [ ] `DnsServer` epoll loop on its own thread: UDP receive → query pipeline → send, using the client's size limit.
- [ ] TCP in the same loop: length-prefixed framing, several queries per connection, 10-second idle timeout, a 256-connection cap (accept and close beyond it), non-blocking partial reads and writes.
- [ ] Query log line (§4.5), switchable through config; written from the DNS thread without interleaving lines.
- [ ] Shutdown of the DNS thread through an `eventfd` in the epoll set, then join.
- [ ] `Server` (in the library): from a `Config`, open the repository, load the index, start the DNS thread and the HTTP loop, and expose the bound DNS and HTTP ports plus `stop()`. Startup failures (bind, database) reported as errors.
- [ ] Startup log lines: addresses and ports, auth enabled/disabled (never the key), database path or `in-memory`.
- [ ] `src/main.cpp`: block SIGTERM and SIGINT, read the config (exit 2 on error), start the `Server` (exit 1 on failure), wait for a signal on a dedicated thread, stop the server (stop the HTTP loop through `uWS::Loop::defer` by closing the listen socket), and exit 0.

## Phase 8: Integration tests (§10)

- [ ] Test fixture: start a `Server` in-process with ports 0, an in-memory database, and an optional API key; stop it on teardown.
- [ ] Minimal test clients: a UDP and TCP DNS client (built from the library's wire-format code) and a small blocking HTTP/1.1 client over a socket.
- [ ] API end-to-end: add, list, get, delete by id, bulk delete by owner, delete all, 401 with and without the key, `/healthz` open.
- [ ] DNS end-to-end over UDP and TCP: A, AAAA, CNAME chain, TXT over 255 bytes, MX, wildcard, NXDOMAIN, NODATA, ANY.
- [ ] Add-then-query and delete-then-query: answers change immediately after the API call returns.
- [ ] Truncation: a large record set over UDP without EDNS → TC=1; the same over TCP → full answer.
- [ ] Persistence: start with a temporary database file, add records, stop, start again, and the records still resolve.
- [ ] Malformed packet → FORMERR; non-QUERY opcode → REFUSED.

## Phase 9: Shipping

- [ ] Docker build: confirm both test executables run in the build stage and the static binary starts in the `scratch` image (`docker run --rm -p 5353:53/udp -p 5353:53/tcp -p 8080:8080 microdns`).
- [ ] Manual smoke test against the container: add a record with `curl`, then resolve it with `dig @127.0.0.1 -p 5353`.
- [ ] Add a `/data` directory owned by 65534:65534 to the `scratch` image (create it in the build stage and `COPY --chown=65534:65534` it), so a new named volume mounted there inherits writable ownership.
- [ ] Persistence in the container: `-v microdns-data:/data -e MICRODNS_DB=/data/microdns.db`; records survive a container restart. Document in the README that bind mounts need to be writable by uid 65534.
- [ ] `docker stop` exits promptly (SIGTERM handled, no 10-second wait).
- [ ] README: usage, environment variables, API examples with `curl`, and how to point a container's DNS at microdns.
