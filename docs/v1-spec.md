# microdns v1 specification

microdns is a DNS server for development and testing. A developer application adds and removes **records** through an HTTP API, and microdns answers DNS queries for them. Terms in **bold** are defined in [GLOSSARY.md](../GLOSSARY.md). Features deliberately left out of v1 are specified in [v2-spec.md](v2-spec.md) or listed as deferred in [v2.md](v2.md).

## 1. Scope

- microdns is authoritative and **zoneless** ([ADR 0002](adr/0002-zoneless-records.md)). Any valid name can be added without setup, and microdns never forwards queries.
- Supported record types: **A, AAAA, CNAME, TXT, MX**. A record's name may also be a **wildcard** (`*.x`).
- Records persist in SQLite. Queries are answered from an in-memory index ([ADR 0001](adr/0001-sqlite-write-through-and-separate-dns-thread.md)).
- The HTTP API is plain HTTP (no TLS), optionally protected by an **API key**.

## 2. Names

Applies to record names, CNAME targets, MX exchanges and API query filters.

- Input is case-insensitive. Names are stored and returned in lowercase ASCII.
- A trailing dot is optional on input and never present on output (`api.test.` → `api.test`).
- Labels are 1–63 bytes. The whole name is at most 253 characters, excluding a trailing dot. The root name (`""` or `.`) is not a valid record name.
- Allowed label characters: `a–z`, `0–9`, `-`, `_` (so names like `_acme-challenge.x` work).
- `*` is allowed only as the entire leftmost label of a record name (`*.preview.test`). It is not allowed in CNAME targets or MX exchanges.

## 3. Records

### 3.1 Fields

| Field | Type | Rules |
|---|---|---|
| `id` | string | Server-assigned and opaque. Present in responses and ignored on input. |
| `name` | string | A valid name (§2), possibly a wildcard. |
| `type` | string | `A`, `AAAA`, `CNAME`, `TXT` or `MX`; case-insensitive on input, uppercase on output. |
| `ttl` | integer | 0–2147483647. Optional; default **0**. |
| `owner` | string | Optional; 1–255 characters. Omitted or `null` means no owner. Output omits the field when there is no owner. |

Type-specific fields. Exactly the fields for the record's type must be present; extra or missing fields are a 400 error.

| Type | Fields | Rules |
|---|---|---|
| A | `address` | Dotted-quad IPv4. |
| AAAA | `address` | Any IPv6 text form. Output uses the canonical form (RFC 5952). |
| CNAME | `target` | A valid non-wildcard name. |
| MX | `preference`, `exchange` | `preference` is 0–65535. `exchange` is a valid non-wildcard name, or `.` for a null MX (output as `.`). |
| TXT | `text` | UTF-8 string, 0–4096 bytes. On the wire it is split into 255-byte character strings; the API always returns it joined. |

### 3.2 Record sets and duplicates

- A **record set** is all records sharing a name and type. A query returns the whole set.
- Two records are **duplicates** when owner, name, type and type-specific data are equal. TTL is not part of the comparison. Adding a duplicate stores nothing and returns the existing record (with its original TTL).
- The same data under different owners is stored as separate records. In DNS answers, records with identical data appear only once.
- A DNS answer uses the **lowest TTL** in the record set for every record in it.

### 3.3 CNAME rules

At any one name (wildcard names included, each treated as its own name):

- A CNAME cannot coexist with records of any other type. The rejected add gets 409.
- All CNAME records must have the same target. A CNAME with a different target gets 409. The same target under several owners is allowed, since those are duplicates in the answer.

## 4. DNS behaviour

### 4.1 Transport

- UDP and TCP on the same port (`MICRODNS_DNS_PORT`).
- TCP uses the standard 2-byte length prefix. A connection may carry several queries and is closed after 10 seconds idle. At most 256 TCP connections at once; further connections are accepted and closed immediately.

### 4.2 Request handling

| Situation | Response |
|---|---|
| Packet shorter than 12 bytes, or QR bit set | Dropped, no response. |
| Malformed packet (bad name encoding, compression loop, truncated section), QDCOUNT ≠ 1, or more than one OPT record | FORMERR, echoing the ID (and question if parsed). |
| Opcode other than QUERY | REFUSED. |
| QCLASS other than IN | REFUSED. |
| EDNS version > 0 | BADVERS (extended RCODE 16) with an OPT record. |

Response header: QR=1, AA=1, RA=0, RD copied from the query, question echoed.

### 4.3 Answer logic

For query name `q` and type `T`:

1. **Exact match.** If `q` has records of its own (any type), use them. Otherwise, if `q` is an *empty non-terminal* (it has no records but some descendant does), the answer is NODATA. Otherwise, try a wildcard.
2. **Wildcard.** Find the closest encloser: the longest ancestor of `q` that has records or descendants with records. Only `*.<closest encloser>` can apply (RFC 4592). If it exists, its records are used and the answer records are named `q`. Otherwise NXDOMAIN.
3. **CNAME.** If the matched name has a CNAME and `T` is not CNAME (or ANY), add the CNAME to the answer and restart at step 1 with the target. Repeat while the target is a local name, for at most 8 CNAMEs in total.
   - The target has no records locally → stop. RCODE is NXDOMAIN if the target doesn't exist under steps 1–2, otherwise NOERROR.
   - A loop or more than 8 hops → SERVFAIL with the chain built so far.
4. **Type selection.** Return the record set of type `T`. If there is none, NODATA (NOERROR, empty answer). `ANY` returns every record at the matched name.
5. Queries for types microdns doesn't store (SOA, NS, SRV, …) return NODATA when the name exists and NXDOMAIN when it doesn't.

Negative answers carry no SOA in the authority section. The authority and additional sections are empty apart from the OPT record.

### 4.4 EDNS0 and size limits

- Without OPT in the query, UDP responses are limited to 512 bytes.
- With OPT, the response includes an OPT record (version 0, advertised payload 1232). The UDP limit is the client's advertised size, clamped to 512–1232.
- If a UDP response would exceed the limit, it is sent with TC=1, the question kept and the answer section emptied. TCP responses are not size-limited beyond 65535 bytes.
- Response names are compressed. Decoding the query supports compression pointers, with loop protection.

### 4.5 Query log

When `MICRODNS_LOG_QUERIES` is on, every answered query writes one line to stdout:

```
query client=172.17.0.3:41234 proto=udp name=api.test type=A rcode=NOERROR answers=1
```

Unknown types are logged as `TYPE<n>`. Dropped packets are not logged.

## 5. HTTP API

### 5.1 General

- JSON in and out (`Content-Type: application/json`). Request bodies over 1 MiB get 413.
- Errors have the body `{"error": "<human-readable message>"}`.
- **Auth:** if an API key is configured, every endpoint except `/healthz` requires `Authorization: Bearer <key>`, compared in constant time. A missing or wrong key gets 401 with `WWW-Authenticate: Bearer`.
- Unknown paths get 404 and wrong methods get 405.

### 5.2 Endpoints

| Method and path | Behaviour | Success |
|---|---|---|
| `POST /records` | Body is one record object or an array of them. An array is all-or-nothing: if any element is invalid or conflicts, nothing is stored. Duplicates (§3.2) return the existing record. | 201. Body is the stored record, or an array in input order. |
| `GET /records?name=&type=&owner=` | Lists records matching every given filter; no filters lists all. `name` matches exactly after normalisation (a wildcard name only matches itself). | 200, array of records. |
| `GET /records/{id}` | One record. | 200, or 404. |
| `DELETE /records/{id}` | Deletes one record. | 204, or 404. |
| `DELETE /records?name=&type=&owner=` | Deletes every record matching all given filters. At least one filter is required. | 200, `{"deleted": <n>}`. |
| `DELETE /records?all=true` | Deletes every record. Cannot be combined with filters. | 200, `{"deleted": <n>}`. |
| `GET /healthz` | Liveness; never needs auth. | 200, `{"status": "ok"}`. |

Status codes: 400 for invalid JSON, field values or filter combinations (a `DELETE /records` with no filters and no `all=true`, or `all` alongside filters, or a `type` filter that isn't a supported type). 409 for CNAME conflicts (§3.3).

## 6. Configuration

Configured only through environment variables:

| Variable | Default | Meaning |
|---|---|---|
| `MICRODNS_DNS_PORT` | `53` | DNS port, UDP and TCP. `0` picks an ephemeral port. |
| `MICRODNS_HTTP_PORT` | `8080` | HTTP API port. `0` picks an ephemeral port. |
| `MICRODNS_BIND` | `0.0.0.0` | Listen address for both servers. `::` listens dual-stack (IPv4 and IPv6). |
| `MICRODNS_API_KEY` | unset | Enables API auth. Empty counts as unset. |
| `MICRODNS_DB` | unset | SQLite database path. Unset uses an in-memory database. |
| `MICRODNS_LOG_QUERIES` | `1` | `0` disables the query log. |

An invalid value (a non-numeric or out-of-range port, or an unparsable address) prints an error to stderr and exits with status 2.

On startup microdns logs the bound DNS and HTTP addresses and ports (the real port when `0` was given), whether API auth is enabled (never the key itself), and the database path or `in-memory`.

## 7. Persistence

- Every API write commits to SQLite first, and only then updates the in-memory index. A failed commit returns 500 and leaves the index unchanged.
- On startup every stored record is loaded into the index. Record ids are stable across restarts.
- In the container image the database must be on a mounted volume writable by uid 65534, e.g. `-v microdns-data:/data -e MICRODNS_DB=/data/microdns.db`.

## 8. Process lifecycle

- SIGTERM and SIGINT trigger a clean shutdown: stop accepting connections, stop the DNS thread and the HTTP loop, close SQLite, and exit with status 0.
- A failure to bind a port or open the database at startup exits with status 1 after an error on stderr.

## 9. Architecture

- All logic lives in `libmicrodns`; `src/main.cpp` only reads the environment, starts the server, and waits for a shutdown signal.
- The library exposes a way to start the whole server from a config (ports may be `0`), report the bound ports, and stop it. The integration tests depend on this.
- DNS runs on its own epoll thread. The HTTP API runs on the uWebSockets loop and is the only thread that touches SQLite. The in-memory index sits between them behind a `std::shared_mutex`.
- Dependencies, pinned with FetchContent: nlohmann/json, uWebSockets with uSockets (built without SSL or zlib), the SQLite amalgamation, and GoogleTest (tests only).

## 10. Tests

- `microdns_tests` (in `test/`): unit tests against `libmicrodns`, with no sockets.
- `microdns_integration_tests` (in `test/integration/`): starts the real server in-process on ephemeral ports and talks to it over UDP, TCP and HTTP.
- The Docker build runs both executables, and a failure fails the image build.
