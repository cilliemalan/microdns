# Faults are in-memory rules beside records, checked first

To reach a client's temporary-error paths, microdns can make a name, or a name and type, answer SERVFAIL or not answer at all. Such a **fault** is a rule of its own, with its own `/faults` API, not a kind of record. It is checked before records, wildcards, zones, the cache and forwarding, matches only its exact name, and lives in memory only.

We chose this because a fault is not DNS data: it has no TTL or record data, it applies to every type when no type is given, and a CNAME rule, a duplicate check or the cache's shadowing would all need exceptions for it. Checking it first makes the outcome independent of whatever else is at the name, which is what a test wants: "this lookup fails now". Keeping faults out of SQLite means a forgotten fault cannot outlive the process that set it up.

## Considered Options

- **A pseudo record type** (`"type": "FAULT"` in `/records`): rejected because faults would need exceptions in record validation, the CNAME rules, the index, the cache purge and persistence, and every record listing would have to filter them out. Its one advantage, that `DELETE /records?owner=` would clean faults up too, is met by `DELETE /faults?owner=`.
- **Ranking faults below local records**: rejected because a test then has to delete the records at a name to make it fail, and restore them afterwards.
- **Faults covering names below them, or wildcard faults**: rejected for now; exact names cover the cases asked for, and a name-and-descendants rule can be added later without changing these.

## Consequences

- A fault's owner is cleaned up with `DELETE /faults?owner=`, a second call beside `DELETE /records?owner=`.
- Faults are lost on restart, unlike records and API zones.
- A query that follows a CNAME into a faulted name is not affected; the fault has to be set at the name the client asks for.
