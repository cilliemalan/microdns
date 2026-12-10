# microdns v4 specification

v4 extends [v3](v3-spec.md). Everything in the v1, v2 and v3 specifications still holds unless a section here changes it. Terms in **bold** are defined in [GLOSSARY.md](../GLOSSARY.md). The changes come from [todo.md](todo.md); a section is added here as each item is specified.

## 1. Scope

v4 adds:

- **Faults**: rules that make a name, or a name and type, answer SERVFAIL or get no reply at all, so a client's temporary-error paths can be tested ([ADR 0005](adr/0005-faults-are-rules-beside-records.md)).
- **TLSA records** (RFC 6698), so DANE lookups can be tested (§3).
- **Empty non-terminals are forwarded** outside zones, so a validating client can build the DNSSEC chain through microdns (§4, [ADR 0006](adr/0006-dnssec-passes-through-local-answers-stay-unsigned.md)).

## 2. Faults

### 2.1 Definition

A fault has:

- `name`: a valid non-wildcard name (v1 §2). It matches only that exact name, compared case-insensitively. It never matches names below it, a name reached through a CNAME, or a name answered by a wildcard record.
- `type` (optional): any type name the query log uses (v2 §7), such as `MX`, `TLSA` or `TYPE52`, except `ANY`. Without it the fault matches every query type, `ANY` included.
- `action`: `servfail` or `drop`.
- `owner` (optional): as for records (v1 §3), so one party can list and remove its own faults.
- `id`: assigned by the server, a decimal string, never reused while the process runs.

At most one fault exists per name and type, where "no type" counts as a type of its own. Adding a fault for a name and type that already has one replaces it: the old fault and its id are gone.

Faults are kept in memory only and lost on restart. They are not records: they never appear in `/records`, and `DELETE /records` never removes them.

### 2.2 Answer logic

Faults are checked first, before local records, wildcard records, zones, the cache and forwarding. A query is subject to faults once it has passed the checks of v1 §4.2 (a parsed QUERY of class IN, with no EDNS version above 0); FORMERR, REFUSED and BADVERS responses are unaffected.

When a fault matches the query's name and type, a fault with that exact type wins over a fault without a type at the same name. Then:

- `servfail`: the response is SERVFAIL with the question echoed, no records in any section, AA=0, RA as for any other response (v2 §5), and an OPT record when the query had one.
- `drop`: no response is sent. Over UDP the datagram is ignored. Over TCP nothing is written for that query; the connection stays open, later queries on it are answered as usual, and it is closed when idle as before.

A fault changes nothing else: the cache is neither read nor written, nor purged, for a faulted query, and removing the fault restores the answer the name had before, cached or not.

### 2.3 API

| Method and path | Behaviour | Success |
|---|---|---|
| `POST /faults` | Adds one fault, replacing the fault for the same name and type. | 201, the fault. |
| `GET /faults?owner=` | Lists the faults, all or one owner's, sorted by name, then the fault without a type, then by type code. | 200, array of faults. |
| `PUT /faults/{id}` | Replaces one fault's name, type, action and owner, keeping its id. Unlike `POST`, it never replaces another fault: 409 when another fault has the new name and type. | 200, the fault; 404 when no fault has that id. |
| `DELETE /faults/{id}` | Deletes one fault. | 204; 404 when no fault has that id. |
| `DELETE /faults?owner=` | Deletes every fault of that owner. | 200, `{"deleted": <n>}`. |
| `DELETE /faults?all=true` | Deletes every fault. | 200, `{"deleted": <n>}`. |

`DELETE /faults` with neither `owner` nor `all=true`, or with both, is 400. Unknown query parameters, unknown body fields, a missing or invalid `name` or `action`, and an invalid `type` or `owner` are 400 with an error message, as for records. These endpoints need the **API key**.

A fault in JSON; `type` and `owner` are left out when absent:

```json
{"id": "7", "name": "mail.example.test", "type": "MX", "action": "servfail", "owner": "remailer"}
```

### 2.4 Query log

`source` gains the value `fault` for a query answered or dropped by a fault. A `servfail` fault logs RCODE SERVFAIL. A `drop` fault logs `rcode=-` on stdout and `"rcode": null` in `GET /queries`, with 0 answers.

### 2.5 Web UI

- Faults are listed in the records view's table, titled "Records and faults", fetched with the records every 2 s; if either list fails to load, the error replaces the table. A fault's row shows its name, type ("Any type" when absent), "Fault: SERVFAIL" or "Fault: No reply" in the data column as a badge, no TTL, and its owner. At each name the fault rows come first, the one without a type before the typed ones, then the records. A record that a fault at its name matches (the same type, or no type) is dimmed and marked "(blocked by fault)".
- The filters apply to both kinds of row: the name, the owner (whose options are the owners of records and faults), the type (whose options add NS, SOA and HTTPS, and which also keeps the faults without a type), and **Show**: records and faults, records only (`show=records`) or faults only (`show=faults`). The count reads "N records, M faults", or "x of N records, y of M faults" when filtered. The old route `#/faults` is replaced by `#/records?show=faults`; there is no separate faults view.
- **Add fault** opens a dialog with name, a type selector (any type, or one of the types the records view offers plus NS, SOA and HTTPS), the action and an optional owner, and sends `POST /faults`. **Edit** on a fault row opens the same dialog filled in and sends `PUT /faults/{id}`. Server errors, such as the 409, appear in the dialog; a fault deleted meanwhile is reported there, as for records.
- **Delete** on a fault row asks for confirmation, then sends `DELETE /faults/{id}`. With an owner filter, **Delete <owner>'s faults** asks for confirmation stating the count, then sends `DELETE /faults?owner=`. **Delete all faults** asks for confirmation stating the count, then sends `DELETE /faults?all=true`. None of them touch records, nor do the records' bulk deletes touch faults.
- The query log shows the source `fault` as a badge and an RCODE of null as "no reply".

## 3. TLSA records

### 3.1 Definition

TLSA (type 52) joins the stored types of v1 §3.1 and v2 §3.1:

| Type | Fields | Rules |
|---|---|---|
| TLSA | `usage`, `selector`, `matching_type`, `data` | Each number is 0–255; values without an assigned meaning are accepted. `data` is the certificate association data in hex: an even number of hex digits, 2–8192 of them (1–4096 bytes), in either case, with no spaces or prefix. It is output in lowercase. |

The v1 name rules already allow TLSA names such as `_25._tcp.mx.example.test`. Two TLSA records are duplicates (v1 §3.2) when their numbers and their data bytes are equal, whatever the case of the hex they were given in.

A TLSA record is stored, listed, filtered, replaced (`PUT /records`), edited and deleted like every other type, and answers queries for type 52 the same way, wildcards and CNAME chains included. Its RDATA on the wire is the three numbers as one byte each, then the data bytes (RFC 6698 §2.1). In the `data` column it is stored as `<usage> <selector> <matching_type> <hex>`, so no schema change is needed.

A TLSA record in a cached forwarded answer is shown in `GET /cache` with the same fields; one whose RDATA is shorter than 4 bytes or longer than the limit above is shown in the RFC 3597 form (v3 §3.4). The query log names the type `TLSA`, and `TLSA` is accepted wherever a type name is (`/queries?type=`, `/records?type=`, faults).

Without DNSSEC signing no resolver treats these answers as authenticated: this covers lookup and parsing, not a passing DANE check.

### 3.2 Web UI

TLSA is offered wherever the record types are: the records view's type filter, the record dialog, and the faults dialog. The dialog shows Usage, Selector and Matching type as number inputs (0–255) and Association data as a text input. The records table shows the data as `<usage> <selector> <matching_type> <hex>`, like `dig`.

## 4. DNSSEC through forwarding

A validating client (DO set, building the chain itself) asks for the DNSKEY and DS records of every name from the answer up to the root. With a local record such as `grill-probe.test`, the names above it (`test` and the root) were empty non-terminals, answered locally with NODATA, so `. DNSKEY` and `test DS` never reached the upstream and every chain broke, for local and forwarded names alike.

### 4.1 Answer logic

v2 §5 step 1 changes: with an upstream configured, an empty non-terminal outside every zone, the root included, is not local; it is forwarded (step 3), like a name with no records. A local CNAME chain ending at one forwards it as its target. Inside a zone an empty non-terminal is still NODATA with the zone's SOA, and without an upstream it is still NODATA, as in v1.

Because such names are never answered locally, a new record no longer shadows the cached answers of its ancestors: v3 §3.3 no longer drops "every ancestor that became an empty non-terminal because of a new record".

### 4.2 What is not changed

- Forwarded replies stay byte for byte as the upstream sent them (v2 §6), except the ID and RA: DO, CD, the EDNS buffer size, RRSIG, NSEC and NSEC3 records and AD all pass through. A reply larger than the client's UDP limit is truncated to the question with TC set, and the client retries over TCP.
- Local answers are not signed and carry AD=0. Under a signed parent, a validator finds a signed denial (the root's NSEC proving `.test` does not exist) or a signed delegation without the local data, so it cannot accept a local answer as secure or as provably unsigned. microdns does not try to change that: a client that validates must exempt the local names, for instance with a negative trust anchor (RFC 7646) for the test domain.

## 5. Tests

- Unit tests for the fault set (matching, precedence of a typed fault, replacement, removal by id, owner and all, ordering), the fault JSON, the answer logic with a fault, and the query log forms.
- Integration tests through a whole server with an in-process upstream: SERVFAIL and no reply over UDP and TCP, for a name inside a zone and a forwarded name, a fault over a local record, and that removing the fault restores the earlier answer.
- Client tests for the faults in the records view (order, blocked records, filters, add, edit, delete) and the query log's fault rows; unit and integration tests for `PUT /faults/{id}`.
- Unit tests for TLSA: JSON parsing and output (ranges, hex rules, case), the stored text form, the RDATA wire form, duplicates, and the cache's reading of relayed TLSA RDATA. Integration tests that add a TLSA record over the API and read the exact RDATA back over UDP and TCP. Client tests for the TLSA dialog fields and table text.
- Unit tests that empty non-terminals and the root are forwarded outside zones and stay local inside one or without an upstream, and that a new record keeps its ancestors' cached answers. An integration test with the in-process upstream that the parent and the root of a local record reach the upstream with DO set, over UDP and TCP.
