# microdns v3 specification

v3 extends [v2](v2-spec.md). Everything in the v1 and v2 specifications still holds unless a section here changes it. Terms in **bold** are defined in [GLOSSARY.md](../GLOSSARY.md).

## 1. Scope

v3 adds:

- A cache of forwarded answers ([ADR 0004](adr/0004-cache-forwarded-answers.md)), with an API to list and evict **cached answers**.
- Editing a single **record** in place.
- Configuration details in `GET /healthz`.
- A web UI for managing records and zones and for watching the **query log** and the cache.

With no upstream configured, DNS answers are the same as in v2.

## 2. Records

### 2.1 Updating one record

`PUT /records/{id}` replaces one record in place.

- The body is one record object. Its `name` and `type` must equal the stored record's; otherwise 400. To move a record to another name or type, delete it and add a new one.
- The record keeps its id. Its data, `ttl` and `owner` come from the body; a missing `ttl` is 0 and a missing `owner` clears it.
- A body equal to another record in the same **record set** returns 409 and changes nothing.
- The CNAME rules (v1 §3.3) apply to the result, as for `PUT /records?name=&type=`.
- 404 when no record has that id. Success is 200 with the updated record.
- DNS answers switch from the old record to the new one with no moment in which the record set lacks both.

## 3. Cache

### 3.1 What is cached

- A cached answer is keyed by query name and query type. The name is normalised as the query log normalises it (v2 §7): lowercased, without a trailing dot, and with bytes outside v1 §2 kept in the query log's escaped text form.
- An upstream reply is a **negative** answer when its RCODE is NXDOMAIN, or NOERROR with no answer record of the query type once CNAMEs in the answer section are followed (NODATA). Any other NOERROR reply is a **positive** answer. Both keep their answer section, so a negative answer can hold a CNAME chain.
- A positive answer lives for the lowest TTL among its answer records.
- A negative answer is cached only when its authority section holds an SOA, even when it has a CNAME chain. It lives for the lowest of its answer records' TTLs, the SOA's TTL and the SOA's MINIMUM field, as in RFC 2308.
- The lifetime is capped at `MICRODNS_CACHE_MAX_TTL`. A lifetime of 0 is not cached.
- Never cached: SERVFAIL and every other RCODE, timeouts, replies that are still truncated after the TCP retry, replies whose answer and authority sections together exceed 8192 bytes on the wire, and replies to queries that bypass the cache (§3.2).
- A cached answer holds the reply's answer and authority sections. The additional section is not kept, apart from OPT, which is rebuilt per client (§3.2).
- Storing a reply for a key that is already cached replaces the earlier cached answer, with a new lifetime and `cached` time, and counts as its most recent use. Concurrent queries for the same key are not merged.
- At most `MICRODNS_CACHE_SIZE` cached answers are kept. When a new one would exceed that, the least recently used one is dropped. Only serving a cached answer counts as a use; listing it (§3.4) does not. An expired cached answer is never served, and is dropped when next looked up or listed.
- The cache is in memory only and lost on restart.

### 3.2 Answer logic

v2 §5 step 3 becomes:

3. **Upstream configured.** If the query may use the cache and a cached answer exists for its name and type, serve it. Otherwise forward (v2 §6) and cache the reply where §3.1 allows.

- Queries with the DO or CD bit set, and queries of type ANY, bypass the cache: they are always forwarded, and their replies are not cached.
- A served cached answer has the client's ID, the client's question, RD copied from the query, RA=1, AA=0, AD=0 and CD=0. TC is set only by truncation.
- Every TTL in a served cached answer, authority SOA included, is the TTL the upstream sent minus the whole seconds since it was cached, and at most the cached answer's `remaining` (§3.4). Clients therefore never keep an answer longer than microdns does.
- The response carries an OPT record when the query did (v1 §4.4), and is truncated to the client's UDP limit like any other response.
- A local CNAME chain whose target is forwarded (v2 §5) uses the cache for the target in the same way. A served cached answer then has the cached answer's RCODE, with the local chain before its records.

### 3.3 Shadowed answers

Local records and zones are checked before the cache, so a cached answer whose name now gets a **local answer** or falls inside a **zone** can never be served. Whenever records or zones change, the cache drops every such cached answer, so the API (§3.4) never lists one. This covers:

- the name of a record that was added or replaced, for every type, since a CNAME there changes every type;
- every name below the parent of a new **wildcard record**;
- every ancestor that became an empty non-terminal because of a new record (dropped in v4 §4.1: those are forwarded now);
- every name at or below a new zone.

Deleting records or zones drops nothing.

### 3.4 API

| Method and path | Behaviour | Success |
|---|---|---|
| `GET /cache?name=&type=` | Lists the unexpired cached answers matching every given filter, sorted by name and then type. `name` matches exactly after normalisation; `type` is any type name the query log uses. | 200, array of cached answers. |
| `DELETE /cache?name=&type=` | Drops the cached answers matching every given filter; with no filters, empties the cache. | 200, `{"deleted": <n>}`. |

When `MICRODNS_CACHE_SIZE` is 0, both return 404. These endpoints need the **API key**.

A cached answer:

```json
{
  "name": "example.com",
  "type": "A",
  "rcode": "NOERROR",
  "records": [
    {"name": "example.com", "type": "A", "ttl": 300, "address": "93.184.215.14"}
  ],
  "ttl": 300,
  "remaining": 212,
  "cached": "2026-12-09T10:15:30.123Z"
}
```

- `records` is the answer section, with each record's TTL as the upstream sent it. A negative answer's records are empty or a CNAME chain (§3.1).
- A record of a type microdns supports (v2 §3) uses the same fields as `/records`, without `id` and `owner`, when those fields can express its data. Any other record is `{"name": …, "type": "<name or TYPEnnn>", "ttl": …, "data": "<RFC 3597 hex>"}`. This includes a supported type whose data `/records` cannot express, such as TXT that is not UTF-8, a target or name outside v1 §2, or malformed RDATA.
- `ttl` is the cached answer's lifetime after the cap (§3.1), `remaining` the whole seconds left, and `cached` when it was stored.

### 3.5 Query log

`source` gains a third value, `cached`, for responses served from a cached answer, including a local CNAME chain completed from one. `forwarded` keeps meaning that an upstream was asked. The stdout log line's `source=` field matches.

### 3.6 Threading

The DNS thread looks up and stores cached answers; the HTTP thread lists them and drops them (§3.3, §3.4). The cache is shared between the two under a lock that each thread holds only to copy or change entries, never during I/O. No other lock is held at the same time.

A forwarded reply can arrive after a record or zone change has shadowed its name. To keep such a reply out of the cache, the cache has a **generation** counter:

- Every record add or replace (`POST /records`, `PUT /records?name=&type=`, `PUT /records/{id}`) and every zone add increments it as part of its §3.3 purge, even when the purge drops nothing. Deletes do not change it.
- The DNS thread reads the generation *before* it runs the answer logic for a query. It stores the upstream's reply only if the generation is still the same, checked under the cache lock as the reply is stored.
- A change during a forward therefore discards every reply in flight at that moment. Those replies are still sent to their clients.

## 4. Health

`GET /healthz` reports the configuration the web UI needs. It still needs no API key, so none of it may be secret:

```json
{"status": "ok", "started": "2026-12-09T10:00:00.000Z", "upstreams": ["1.1.1.1:53", "8.8.8.8:53"], "cache_size": 10000, "query_log_size": 1000}
```

`started` is when the process started, fixed for its lifetime, so a change means the server restarted. `upstreams` is empty when forwarding is off. The 503 response when the DNS thread has stopped (v2 §2) carries the same fields with `"status": "dns stopped"`.

## 5. Configuration

New variables:

| Variable | Default | Meaning |
|---|---|---|
| `MICRODNS_CACHE_SIZE` | `10000` | Maximum number of cached answers, 0–1000000. `0` disables the cache. |
| `MICRODNS_CACHE_MAX_TTL` | `300` | Upper limit, in seconds, on how long a cached answer lives, 1–86400. `0` is invalid; use `MICRODNS_CACHE_SIZE=0` to disable the cache. |

An invalid value exits with status 2, as in v1. The startup log shows both. The cache has no effect without `MICRODNS_UPSTREAM`.

## 6. Persistence

No schema change. The schema version stays 2.

## 7. Web UI

The web UI is served as in v2: on the HTTP port, without the API key, embedded in the executable. It is for a developer managing a running microdns by hand.

### 7.1 Shell

- Views are hash routes: `#/records` (the default, also for an unknown route), `#/cache`, `#/queries` and `#/zones`. A navigation bar links all four.
- The header shows DNS health, the configured upstreams (or "No upstream"), whether the cache and the query log are on, and "Forget API key" when a key is stored. It reads `GET /healthz` on load and every 5 s.
- When `MICRODNS_API_KEY` is set and no valid key is stored, the page shows the key form (as today) before any view. A 401 during use returns to the key form.
- A failed request shows an error with a retry action in the view that made it. The header keeps working.
- Polling (§7.2, §7.3, §7.4) pauses while the browser tab is hidden and resumes, with an immediate fetch, when it is shown again.
- When `started` in `GET /healthz` changes, the server has restarted. The page then clears the query log table and its `after` cursor (§7.3), and refetches the shown view.
- Every control is a named ui-sdk part, so the page can be driven through `createAgent`.

### 7.2 Records

- A table of every record, one row per record: name, type, data, TTL and owner. Data is formatted per type: the address; the target; the text; `10 mail.example.test`; `10 5 8080 web.example.test`.
- Sorted by name and then type.
- Filters: a name box matching any part of the name, a type selector and an owner selector (listing the owners in use). They filter in the browser and are kept in the route (`#/records?name=web&type=A`) so a view can be linked.
- The list is fetched again every 2 s while the view is shown, since tests change records behind the UI's back. A row being edited or deleted is not disturbed by a refresh.
- **Add** opens a dialog: name, a type selector, the fields for the chosen type, TTL (default 0) and an optional owner. It sends `POST /records`.
- **Edit** on a row opens the same dialog with name and type read-only, and sends `PUT /records/{id}` (§2.1).
- Errors from the server (400, 409) appear in the dialog, which stays open with its input. A 404 on edit says the record no longer exists and offers to close the dialog.
- There is no check for concurrent changes: an edit replaces whatever the record holds at that moment.
- **Delete** on a row asks for confirmation, then sends `DELETE /records/{id}`.
- With an owner selected, **Delete owner's records** asks for confirmation stating the count, then sends `DELETE /records?owner=`. **Delete all records** does the same with `DELETE /records?all=true`.
- An empty list says so and offers Add.

### 7.3 Query log

- A table of entries, newest first: time, client, protocol, name, type, rcode, answer count and source. Source is a badge: local, forwarded or cached.
- While the view is shown it polls `GET /queries?after=<seq>` about every second and adds new entries at the top. It keeps at most the last 1000 entries in the page.
- **Pause** stops polling until resumed; entries that arrive meanwhile appear on resume.
- Filters for name and type, kept in the route like the records filters. Clicking a name in a row filters by it.
- A row whose source is not `local` has **Add record…**, which opens the add dialog (§7.2) with that name filled in. The type is filled in too when microdns supports it, and is otherwise left at the dialog's default. A name that is not a valid record name is rejected by the server's 400 in the dialog.
- **Clear log** asks for confirmation, then sends `DELETE /queries` and empties the table.
- When the query log is disabled (404, or `query_log_size` 0), the view says so and names `MICRODNS_QUERY_LOG_SIZE`.

### 7.4 Cache

- A table of cached answers: name, type, rcode, records (formatted as in §7.2) and remaining TTL, which counts down every second in the page. A row is removed when it reaches 0.
- Filters for name (any part) and type, kept in the route.
- At most the first 500 rows after filtering are shown, with a note "Showing 500 of N" asking to filter further.
- The list is fetched again every 5 s while the view is shown.
- **Evict** on a row sends `DELETE /cache?name=&type=`. **Flush cache** always empties the whole cache, whatever the filters: it asks for confirmation stating the total count from the last fetch, then sends `DELETE /cache`.
- **Make local** on a positive row adds, through `POST /records`, the records at the cached answer's own name that use `/records` fields (§3.4), each with the upstream's TTL and no owner. Records at other names (the rest of a CNAME chain) and records in hex form are left out. The action first asks for confirmation listing the exact records it will add, so a CNAME being pinned instead of an address is visible. It is disabled, with the reason, when no such record exists. Server errors (409) are shown on the row. On success, §3.3 removes the row.
- Negative rows have no Make local.
- When the cache is disabled, or no upstream is configured, the view says which and names the variable.

### 7.5 Zones

- A table of zones: name and source (API or config), sorted by name.
- **Add zone** asks for a name and sends `PUT /zones/{name}`; an invalid name shows the server's error.
- **Delete** on an API zone asks for confirmation, then sends `DELETE /zones/{name}`. Config zones have no Delete and are marked as set by `MICRODNS_ZONES`.

## 8. Tests

- Unit tests for the cache: classification of mixed replies, lifetimes, the cap, negative TTLs, the size limit, replacement and LRU order, expiry, TTL countdown and clamping, bypass rules, every shadowing case in §3.3, and the generation check (§3.6).
- Integration tests with an in-process upstream: a second identical query is served without reaching the upstream; it expires; DO, CD and ANY bypass it; adding a record or zone evicts; the cache API lists and drops; the query log says `cached`.
- `PUT /records/{id}` through the API, including 400, 404 and 409.
- Client tests in Vitest for each view against the fake API in `client/src/test/server.ts`, which gains the cache endpoints, `PUT /records/{id}` and the new health fields. `client/src/agent.test.ts` drives each view through `createAgent`.
