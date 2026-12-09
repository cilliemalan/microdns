# microdns todo

Changes wanted by Remailer, which runs microdns 3.0 as the DNS server of its local environment and tests. Its
resolver is DnsClientX 2.3.1 over UDP with a TCP retry, pointed at microdns with forwarding to `1.1.1.1`. The items
are in priority order and independent of each other. Each gets a section in [v4-spec.md](v4-spec.md) before it is
built.

## Fault injection

Remailer's temporary-error paths (SPF `temperror`, deferred delivery, retryable domain checks) cannot be reached
through microdns: a name either has records, is denied by a zone, or is forwarded.

- [x] A way to make a name, or a name and type, answer SERVFAIL, set and removed over the API like a record, with an
  `owner` so that `DELETE /records?owner=` or its equivalent cleans it up. (`POST /faults`, `GET /faults?owner=`,
  `DELETE /faults/{id}`, `DELETE /faults?owner=` and `?all=true`; v4 spec §2.)
- [x] The same for dropping the query, so the client times out. (`"action": "drop"`; over TCP the connection stays
  open.)
- [x] Decide whether a fault is a kind of record or a rule beside records and zones, how it ranks against a local
  record, a wildcard and a zone at the same name, and how the query log and the web UI show it. (A rule beside
  records, in memory only, matching its exact name and checked before everything else: ADR 0005. Query log source
  `fault`, a dropped query with a null rcode; a Faults view in the web UI.)
- [x] Integration tests: SERVFAIL and no reply over UDP and TCP, for a name inside and outside a zone, and that
  removing the fault restores the earlier answer. (`test/integration/fault_test.cpp`.)

## TLSA records

DANE needs them, and `POST /records` answers `unsupported record type 'TLSA'`.

- [x] Add the `TLSA` type: `usage`, `selector`, `matching_type` (each 0–255) and `data` (hex), at names such as
  `_25._tcp.mx.example.test`. Store, answer, list, edit and show it in the web UI like the other types. (v4 spec §3:
  hex in either case, 1–4096 bytes, output lowercase; stored as `<usage> <selector> <matching_type> <hex>` with no
  schema change; shown in `GET /cache` with the same fields.)
- [x] Unit and integration tests, including the wire form of the record data. (`DnsEndToEndTest.Tlsa` checks the
  RDATA over UDP and TCP and a `PUT` replacement.)

Without DNSSEC signing a resolver will not treat these answers as authenticated, so this covers lookup and parsing,
not a passing DANE check. Signing zones is not asked for.

## DNSSEC validation through forwarding

With local validation on (DO set, the client building the chain itself), every answer through microdns came back
`Indeterminate` in DnsClientX, for local records and for signed real names alike:

- `grill-probe.test MX` (a local record): "The answer was unsigned and no secure unsigned delegation proof was
  found."
- `cloudflare.com MX` (forwarded, signed): "No usable DNSKEY RRset was returned for ."

`dig -p 2053 @127.0.0.1 +dnssec . DNSKEY` does return the keys with AD set, so the cause is not yet known: it may be
how microdns forwards the validator's queries (DO or CD handling, EDNS buffer size, truncation and the TCP retry,
RRSIGs dropped from a section), or how DnsClientX builds the chain over plain UDP.

- [x] Reproduce with DnsClientX (`Resolve(name, type, requestDnsSec: true, validateDnsSec: true)`), against microdns
  and against `1.1.1.1` directly, and compare the replies to the DNSKEY, DS and RRSIG queries byte for byte.
  (Forwarded replies matched `1.1.1.1` byte for byte apart from the ID, TTLs and the upstream's own record order.
  The failures began once a local record existed: `grill-probe.test` made `test` and the root empty non-terminals,
  answered locally with NODATA, so `. DNSKEY` and `test DS` never reached the upstream.)
- [x] If microdns changes a forwarded reply in a way that breaks validation, fix it and add an integration test with
  the in-process upstream. If the cause is the client, record that here and close the item. (Empty non-terminals
  outside every zone are now forwarded: v4 spec §4, ADR 0006,
  `ForwardingTest.EmptyNonTerminalsAboveLocalRecordsAreForwarded`. DnsClientX now validates `cloudflare.com A` and
  `example.com A` as Secure through microdns. It still reports `cloudflare.com MX` as Bogus, also against `1.1.1.1`
  directly, while `delv` fully validates it through microdns: a DnsClientX bug.)
- [x] Decide what a validating client should see for a local record under a signed parent such as `com`: today it
  cannot prove the answer is legitimately unsigned. (Local answers stay unsigned with AD=0 and microdns fakes no
  proofs, so validators see them as indeterminate or bogus; a validating client must exempt its local names, with a
  negative trust anchor (RFC 7646) where it has one. DnsClientX 2.3.1 has none, so Remailer must skip validation
  for its local names itself. ADR 0006.)
