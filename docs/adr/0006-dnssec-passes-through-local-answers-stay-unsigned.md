# DNSSEC passes through; local answers stay unsigned

Remailer validates DNSSEC in its client (DnsClientX, DO set, building the chain itself) with microdns as its only resolver. Every answer came back indeterminate. Comparing microdns with `1.1.1.1` showed that forwarded replies were relayed byte for byte, RRSIGs and all. The cause was the local record `grill-probe.test`: it made `test` and the root **empty non-terminals**, which v1 answers locally with NODATA, so `. DNSKEY` and `test DS` never reached the upstream and no chain could be built, not even for `cloudflare.com`.

We decided:

1. **Outside every zone, an empty non-terminal is forwarded** when an upstream is configured, the root included. Only names with records, wildcard matches and names in zones are local. This is what [ADR 0003](0003-zones-decide-only-what-is-missing.md) already intended when it rejected inferring zones from records ("one record at `api.github.com` would silently stop all of `com` from forwarding"): the empty non-terminal rule still did that to `com` itself.
2. **Local answers are not signed, and microdns does not fake proofs for them.** The root's signed NSEC proves `.test` does not exist, and a signed parent like `com` delegates its children with signed DS or NSEC records, so no unsigned local answer can be shown to be legitimately insecure. A validating client sees a local answer as indeterminate or bogus, and must exempt the local names itself, preferably with a negative trust anchor (RFC 7646) for the test domain.

## Considered Options

- **Sign local zones**, with a trust anchor the client would have to configure: not asked for, and it needs key management, NSEC/NSEC3 and signing on every change for a development server.
- **Answer DS for local names with an unsigned NODATA**: a validator still checks the parent's signed denial, so it gains nothing.
- **Keep empty non-terminals local, but forward DNSSEC types (DS, DNSKEY) at them**: fixes the chain but makes one name answer differently by type, for no benefit over forwarding the name.

## Consequences

- A name above a local record outside every zone resolves as it does upstream, for every type, and its answers may be cached. A record no longer purges its ancestors' cached answers.
- Inside a zone, and without an upstream, nothing changes.
- DnsClientX 2.3.1 has no negative trust anchors, so Remailer has to skip validation for its local names itself. It also reports `cloudflare.com MX` as bogus against `1.1.1.1` directly, while `delv` validates the same reply through microdns: a client bug, not a microdns one.
