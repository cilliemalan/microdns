# microdns todo

Changes wanted by Remailer, which runs microdns 3.0 as the DNS server of its local environment and tests. Its
resolver is DnsClientX 2.3.1 over UDP with a TCP retry, pointed at microdns with forwarding to `1.1.1.1`. The items
are in priority order and independent of each other. None has a spec yet; write one before building.

## Fault injection

Remailer's temporary-error paths (SPF `temperror`, deferred delivery, retryable domain checks) cannot be reached
through microdns: a name either has records, is denied by a zone, or is forwarded.

- [ ] A way to make a name, or a name and type, answer SERVFAIL, set and removed over the API like a record, with an
  `owner` so that `DELETE /records?owner=` or its equivalent cleans it up.
- [ ] The same for dropping the query, so the client times out.
- [ ] Decide whether a fault is a kind of record or a rule beside records and zones, how it ranks against a local
  record, a wildcard and a zone at the same name, and how the query log and the web UI show it.
- [ ] Integration tests: SERVFAIL and no reply over UDP and TCP, for a name inside and outside a zone, and that
  removing the fault restores the earlier answer.

## TLSA records

DANE needs them, and `POST /records` answers `unsupported record type 'TLSA'`.

- [ ] Add the `TLSA` type: `usage`, `selector`, `matching_type` (each 0–255) and `data` (hex), at names such as
  `_25._tcp.mx.example.test`. Store, answer, list, edit and show it in the web UI like the other types.
- [ ] Unit and integration tests, including the wire form of the record data.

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

- [ ] Reproduce with DnsClientX (`Resolve(name, type, requestDnsSec: true, validateDnsSec: true)`), against microdns
  and against `1.1.1.1` directly, and compare the replies to the DNSKEY, DS and RRSIG queries byte for byte.
- [ ] If microdns changes a forwarded reply in a way that breaks validation, fix it and add an integration test with
  the in-process upstream. If the cause is the client, record that here and close the item.
- [ ] Decide what a validating client should see for a local record under a signed parent such as `com`: today it
  cannot prove the answer is legitimately unsigned.
