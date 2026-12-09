# Zones decide only what happens to names without records

A zone is a name microdns declares as its own, together with every name below it. Zones do not gate where records may be added: any name can still hold records, in a zone or not, as in [ADR 0002](0002-zoneless-records.md). A zone only decides the answer for a name microdns has nothing for. The rule, in order:

1. A name with local records, a wildcard match or local descendants is answered locally, NODATA included. (Since [ADR 0006](0006-dnssec-passes-through-local-answers-stay-unsigned.md), a name with only local descendants is forwarded when it is outside every zone.)
2. Otherwise, inside a zone: NXDOMAIN, with the zone's SOA.
3. Otherwise, with an upstream configured: forward.
4. Otherwise: NXDOMAIN, as in v1.

The SOA is synthesized per zone, never stored, with a minimum of 0 so negative answers are not cached. Zones are registered through the API and persisted, or fixed through `MICRODNS_ZONES`.

We chose this because forwarding exists to let a container use microdns as its only resolver, which needs no more than "these names are mine, forward the rest". It keeps the v1 promise that a test adds `api.test` and it resolves with no setup, and with no zones and no upstream the behaviour is identical to v1.

This supersedes the consequence in ADR 0002 that zones must be revisited before forwarding.

## Considered Options

- **Conventional zones** (a record must lie inside a registered zone, with stored SOA and NS): rejected because it breaks zero-setup record adds and makes every test register a zone first.
- **No zones, forward whatever has no records**: rejected because a missing test name would leak to the upstream, and might even resolve there.
- **Infer zones from stored records** (e.g. treat the top-level label of any record as local): rejected because one record at `api.github.com` would silently stop all of `com` from forwarding.

## Consequences

- A record outside every zone overrides that one name while its siblings still forward. This is allowed, though it is not the use case the design serves.
- A name that is missing and outside every zone is forwarded, so a typo in a test domain that was never declared as a zone reaches the upstream. Declaring the zone is what prevents the leak.
- Negative answers outside zones still carry no SOA, since there is no zone to name it after.
