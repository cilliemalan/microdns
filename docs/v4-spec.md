# microdns v4 specification

v4 extends [v3](v3-spec.md). Everything in the v1, v2 and v3 specifications still holds unless a section here changes it. Terms in **bold** are defined in [GLOSSARY.md](../GLOSSARY.md). The changes come from [todo.md](todo.md); a section is added here as each item is specified.

## 1. Scope

v4 adds:

- **Faults**: rules that make a name, or a name and type, answer SERVFAIL or get no reply at all, so a client's temporary-error paths can be tested ([ADR 0005](adr/0005-faults-are-rules-beside-records.md)).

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

- A fifth view, `#/faults`, linked from the navigation bar: a table of faults with name, type ("Any type" when absent), action and owner, sorted as the API sorts them, fetched again every 2 s while shown.
- **Add fault** opens a dialog with name, a type selector (any type, or one of the types the records view offers plus NS, SOA and HTTPS), the action and an optional owner, and sends `POST /faults`. Server errors appear in the dialog.
- **Delete** on a row asks for confirmation, then sends `DELETE /faults/{id}`. **Delete all faults** asks for confirmation stating the count, then sends `DELETE /faults?all=true`.
- The query log shows the source `fault` as a badge and an RCODE of null as "no reply".

## 3. Tests

- Unit tests for the fault set (matching, precedence of a typed fault, replacement, removal by id, owner and all, ordering), the fault JSON, the answer logic with a fault, and the query log forms.
- Integration tests through a whole server with an in-process upstream: SERVFAIL and no reply over UDP and TCP, for a name inside a zone and a forwarded name, a fault over a local record, and that removing the fault restores the earlier answer.
- Client tests for the faults view and the query log's fault rows.
