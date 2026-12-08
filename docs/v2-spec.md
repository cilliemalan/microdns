# microdns v2 specification

v2 extends [v1](v1-spec.md). Everything in the v1 specification still holds unless a section here changes it. Terms in **bold** are defined in [GLOSSARY.md](../GLOSSARY.md). What remains deferred is listed in [v2.md](v2.md).

## 1. Scope

v2 adds:

- **Zones**, with a synthesized SOA in negative answers ([ADR 0003](adr/0003-zones-decide-only-what-is-missing.md)).
- Forwarding to an **upstream**, so a container can use microdns as its only resolver.
- A **query log** API.
- SRV and PTR records.
- Replacing a whole **record set** in one call.
- Fixes to v1 behaviour (§2).

With no zones and no upstream configured, DNS answers are the same as in v1 apart from §2.

## 2. Changes to v1 behaviour

- **UDP reply address.** A UDP response is sent from the address the query arrived at, also when microdns listens on `0.0.0.0` or `::` on a host with several addresses.
- **HTTP bind address.** `MICRODNS_HTTP_BIND` sets the HTTP listen address on its own. It defaults to `MICRODNS_BIND`.
- **Health.** `GET /healthz` returns 503 with `{"status": "dns stopped"}` when the DNS thread is no longer running.
- **AA bit.** AA is set only on **local answers** with RCODE NOERROR or NXDOMAIN. FORMERR, REFUSED, BADVERS and SERVFAIL responses have AA=0.
- **Duplicate adds.** `POST /records` returns 200 instead of 201 when every record in the request was a duplicate and nothing was stored. This breaks clients that check for exactly 201.
- **Stdout query log.** Writing a log line never blocks the DNS thread. Lines go through a bounded queue to a writer thread; when the queue is full, lines are dropped.
- **Index failure.** If a write commits to SQLite but cannot be applied to the index, the process aborts. A restart rebuilds the index from SQLite.

## 3. Records

### 3.1 New types

| Type | Fields | Rules |
|---|---|---|
| SRV | `priority`, `weight`, `port`, `target` | Each number is 0–65535. `target` is a valid non-wildcard name, or `.` for "service not available" (output as `.`). |
| PTR | `target` | A valid non-wildcard name. |

The v1 name rules already allow SRV names (`_http._tcp.api.test`) and reverse names (`1.2.0.192.in-addr.arpa`). An SRV target is never compressed on the wire.

### 3.2 Replacing a record set

`PUT /records?name=&type=` replaces every record at that name and type, whatever its **owner**, in one transaction.

- Both `name` and `type` are required. The body is an array of record objects; each one's `name` and `type` must equal the query parameters.
- Each new record carries its own `owner`. Duplicates inside the body collapse as in v1 §3.2.
- An empty array deletes the record set.
- The CNAME rules (v1 §3.3) apply to the result. A conflict returns 409 and changes nothing.
- Success is 200 with the new record set as an array. Every record in it has a new id.
- DNS answers switch from the old set to the new one with no moment in which the name has neither.

## 4. Zones

### 4.1 Definition

- A zone is a valid non-wildcard name. The root cannot be a zone.
- A name is *inside* a zone when it equals the zone's name or lies below it. Zones may nest; the *enclosing zone* of a name is the closest one.
- Records may be added at any name, inside a zone or not. Deleting a zone does not delete records.
- A zone's own name always exists, even with no records.

### 4.2 Sources

- **API zones** are registered through the API (§4.3) and persisted in SQLite.
- **Config zones** come from `MICRODNS_ZONES` and cannot be deleted through the API.

### 4.3 API

| Method and path | Behaviour | Success |
|---|---|---|
| `PUT /zones/{name}` | Registers a zone. No body. | 201 when created, 200 when it already existed. Body is the zone. |
| `GET /zones` | Lists every zone. | 200, array of zones. |
| `DELETE /zones/{name}` | Deletes an API zone. | 204; 404 when unknown; 409 for a config zone. |

A zone is `{"name": "test", "source": "api"}`, with `source` either `api` or `config`. An invalid name gets 400. These endpoints need the **API key** like `/records`.

### 4.4 SOA

Each zone has a synthesized SOA, never stored and not addable through the API:

| Field | Value |
|---|---|
| MNAME | `ns.<zone>` |
| RNAME | `hostmaster.<zone>` |
| SERIAL | 1 |
| REFRESH, RETRY, EXPIRE | 3600, 600, 86400 |
| MINIMUM | 0 |
| TTL | 0 |

- A negative answer (NXDOMAIN or NODATA) for a name inside a zone carries the enclosing zone's SOA in the authority section.
- An SOA query for a zone's own name returns its SOA in the answer section. An ANY query there includes it.
- There are no NS records. An NS query is NODATA.

## 5. Answer logic

For query name `q`, in order:

1. **Local.** If `q` has records, matches a wildcard, or is an empty non-terminal (v1 §4.3 steps 1–2), or is a zone's own name, the answer is local: v1 §4.3 steps 3–5 apply. NODATA carries the SOA when `q` is inside a zone.
2. **Inside a zone.** NXDOMAIN with the enclosing zone's SOA.
3. **Upstream configured.** Forward (§6).
4. **Otherwise.** NXDOMAIN with an empty authority section, as in v1.

The closest-encloser search for wildcards treats a zone's own name as existing.

**CNAME to a non-local name.** When a local CNAME chain ends at a target that falls under step 3, microdns forwards a query for that target with the client's query type and appends the upstream's answer records to the local chain. The response takes the upstream's RCODE and has AA=0. If the upstream fails, the response is SERVFAIL with the local chain. The limit of 8 CNAMEs counts local ones only. When the target falls under step 2 or 4, v1 behaviour holds (NXDOMAIN with the chain).

**Header bits.** RA is 1 on every response when an upstream is configured, and 0 otherwise. AA follows §2.

## 6. Forwarding

- `MICRODNS_UPSTREAM` is a comma-separated list of IP literals, each with an optional port (`1.1.1.1`, `1.1.1.1:5353`, `[2606:4700:4700::1111]:53`). The default port is 53.
- The client's query is forwarded as received, EDNS included, with a new random ID.
- Upstreams are tried in list order. Each gets 2 seconds over UDP. A truncated reply is retried against the same upstream over TCP, within a further 2 seconds.
- Each forwarded query uses a new UDP socket. A reply is accepted only when it comes from the upstream's address and port, and its ID and question match.
- The upstream's reply is relayed as received, with the client's ID restored. Nothing is cached.
- A reply larger than the client's UDP limit (v1 §4.4) is sent as a truncated response, so the client retries over TCP.
- When every upstream fails or times out, the client gets SERVFAIL.
- At most 1024 forwarded queries are in flight at once. Beyond that the client gets SERVFAIL.
- Queries that v1 §4.2 drops or rejects (malformed, non-QUERY opcode, non-IN class, bad EDNS version) are never forwarded.

Forwarding runs on the DNS thread. The answer logic stays free of I/O: it returns a local answer, "forward", or "local CNAME chain, then forward the target", and a separate forwarder owns the upstream sockets and timeouts. The forwarder is unit-tested against a fake upstream.

## 7. Query log API

- The **query log** holds the most recent `MICRODNS_QUERY_LOG_SIZE` queries in memory. It is lost on restart. Size `0` disables it, and the endpoints then return 404.
- Every query that gets a response is recorded, including FORMERR, REFUSED and SERVFAIL. Dropped packets are not.
- It is independent of `MICRODNS_LOG_QUERIES`, which only controls the stdout log.

| Method and path | Behaviour | Success |
|---|---|---|
| `GET /queries?name=&type=&after=` | Lists entries, oldest first, matching every given filter. `name` matches exactly after normalisation. `type` is any type name the stdout log uses (`A`, `SRV`, `TYPE65`, …). `after` returns only entries with a higher `seq`. | 200, array of entries. |
| `DELETE /queries` | Empties the log. Sequence numbers keep counting. | 200, `{"deleted": <n>}`. |

An entry:

```json
{
  "seq": 42,
  "time": "2026-12-08T10:15:30.123Z",
  "client": "172.17.0.3:41234",
  "proto": "udp",
  "name": "api.test",
  "type": "A",
  "rcode": "NOERROR",
  "answers": 1,
  "source": "local"
}
```

`source` is `local` or `forwarded`; a local CNAME chain completed by an upstream counts as `forwarded`. `name` and `type` are omitted when the question could not be parsed. The stdout log line gains a matching `source=` field. These endpoints need the **API key**.

## 8. Configuration

New variables:

| Variable | Default | Meaning |
|---|---|---|
| `MICRODNS_HTTP_BIND` | value of `MICRODNS_BIND` | Listen address for the HTTP API. |
| `MICRODNS_ZONES` | unset | Comma-separated config zones, e.g. `test,internal`. |
| `MICRODNS_UPSTREAM` | unset | Comma-separated upstream resolvers (§6). Unset disables forwarding. |
| `MICRODNS_QUERY_LOG_SIZE` | `1000` | Capacity of the query log. `0` disables it. |

An invalid value exits with status 2, as in v1. The startup log also lists the zones, the upstreams, and the HTTP address.

## 9. Persistence

- The schema version becomes 2, adding a table for API zones. A version 1 database is upgraded in place when opened. There is no downgrade; a v1 binary refuses a version 2 database.
- SRV and PTR records need no schema change.
- SQLite is only touched by one thread at a time ([ADR 0001](adr/0001-sqlite-write-through-and-separate-dns-thread.md)): the starting thread until the servers run, then the HTTP thread. The store's write mutex is removed.

## 10. Build and release

- **CI**: a GitHub Actions workflow runs on every push and pull request. It builds the debug preset, runs both test executables, and runs `docker build`.
- **Publish**: a second workflow runs when a GitHub release is published. From a release tag `vX.Y.Z` it builds the image for `linux/amd64` and `linux/arm64` and pushes `ghcr.io/cilliemalan/microdns` tagged `X.Y.Z`, `X.Y` and `latest`.
- `v1.0.0` is released from v1 code once both workflows exist, before any v2 behaviour lands.
