# microdns v2 implementation plan

Work through the phases in order. Each step is small enough for one commit and is test-first. Section references (§) point to [v2-spec.md](v2-spec.md). After each phase, run `cmake --build --preset debug && ./build/debug/microdns_tests && ./build/debug/microdns_integration_tests`.

## Phase 1: CI and the v1 release (§10)

- [x] CI workflow: on push and pull request, build the debug preset with GCC 13, run both test executables, and run `docker build`.
- [x] Publish workflow: on a published release, build `linux/amd64` and `linux/arm64` and push to `ghcr.io/cilliemalan/microdns` with tags `X.Y.Z`, `X.Y` and `latest`.
- [x] README: how to pull the image from ghcr.
- [ ] Release `v1.0.0` (done by the maintainer) and confirm the image runs.

## Phase 2: Hardening (§2)

- [x] UDP replies leave from the address the query arrived at (`IP_PKTINFO` / `IPV6_RECVPKTINFO` with `recvmsg` and `sendmsg`). Integration test on a host address other than the default.
- [x] `MICRODNS_HTTP_BIND`, defaulting to `MICRODNS_BIND`; startup log shows both addresses.
- [x] `DnsServer` reports whether its thread is running; `/healthz` returns 503 when it is not.
- [x] AA only on local NOERROR and NXDOMAIN answers.
- [x] `POST /records` returns 200 when nothing was stored.
- [x] Stdout log through a bounded queue and a writer thread; lines dropped when full; flushed on shutdown.
- [x] Remove the store's write mutex. Abort when an index insert fails after a commit.
- [x] Rename the `owner` parameter in `answer.cpp` so "owner" only means the record's **owner** label.

## Phase 3: Replace record set (§3.2)

- [x] Repository: delete a record set and insert its replacement in one transaction.
- [x] Index: swap a record set under one exclusive lock.
- [x] Store: `replace(name, type, records)` with duplicate collapsing and the CNAME rules checked against the result.
- [x] API: `PUT /records?name=&type=`, with 400 for missing parameters or mismatched records and 409 for conflicts.
- [x] Integration test: queries during a replace never see NXDOMAIN or an empty answer.

## Phase 4: SRV and PTR (§3.1)

- [x] `RecordType`, data types, validation and JSON for SRV and PTR.
- [x] Wire encoding: SRV with an uncompressed target, PTR with a compressed one.
- [x] Repository text encoding and round trip.
- [x] End-to-end tests over UDP and TCP.

## Phase 5: Query log API (§7)

- [x] Bounded ring buffer of entries with sequence numbers, safe for one writer (DNS thread) and one reader (HTTP thread).
- [x] DNS thread records every answered query; `source` is `local` for now.
- [x] `MICRODNS_QUERY_LOG_SIZE`; `0` disables the buffer.
- [x] `GET /queries` with `name`, `type` and `after` filters; `DELETE /queries`; 404 when disabled.
- [x] Add `source=` to the stdout log line.
- [x] End-to-end test: query over DNS, then assert it through the API.

## Phase 6: Zones and SOA (§4, §5)

- [x] Schema version 2 with a zones table; in-place upgrade from version 1, tested with a v1 database file.
- [x] Zone set shared with the DNS thread: API zones plus config zones, with an enclosing-zone lookup.
- [x] `MICRODNS_ZONES` parsing and validation; startup log lists zones.
- [x] API: `PUT /zones/{name}`, `GET /zones`, `DELETE /zones/{name}` (409 for config zones).
- [x] `Response` gains an authority section; encoding and truncation handle it.
- [x] Synthesized SOA: in negative answers inside a zone, and as the answer to SOA and ANY queries at a zone's own name.
- [x] Answer logic: a zone's own name always exists; the wildcard closest-encloser search honours it.
- [x] Unit tests for nested zones, and for names outside every zone behaving as in v1.

## Phase 7: Forwarding (§5, §6)

- [x] `MICRODNS_UPSTREAM` parsing (IPv4, IPv6, optional ports); startup log lists upstreams.
- [x] Answer logic returns a decision: local answer, forward, or local CNAME chain then forward the target. No I/O.
- [x] Forwarder state machine, driven by events and a clock so it runs in unit tests against a fake upstream: random ID, per-query UDP socket, reply validation, 2-second timeout, next upstream, SERVFAIL when all fail.
- [x] TCP retry on a truncated upstream reply. (The state machine already switches to TCP on a truncated UDP reply; what remains is the upstream TCP connection and framing in the DNS loop.)
- [x] Wire the forwarder into the DNS epoll loop for UDP and TCP clients; relay replies with the client's ID; truncate for the client's UDP limit.
- [x] 1024 in-flight limit.
- [x] CNAME completion: append upstream answers to the local chain, upstream RCODE, AA=0, SERVFAIL on failure.
- [x] RA=1 on every response when an upstream is configured.
- [x] Query log `source` is `forwarded` where it applies.
- [x] Integration tests with a second in-process microdns as the upstream: forward, zone NXDOMAIN not forwarded, local records win, upstream down, CNAME to an upstream name. (`test/integration/forwarding_test.cpp` against `DnsServer`; `ServerForwarding` in `server_test.cpp` through `Server` with `MICRODNS_UPSTREAM`.)

## Phase 8: Shipping

- [x] README: zones, forwarding, the query log API, new record types, new variables, and using microdns as a container's only resolver.
- [x] Manual smoke test against the container with a real upstream. (2026-12-08, `MICRODNS_UPSTREAM=1.1.1.1,8.8.8.8`, `MICRODNS_ZONES=example.test`: local A with AA; zone NXDOMAIN with SOA, not forwarded; zone SOA; forwarded A/AAAA over UDP and TCP with RA=1 and AA=0; local CNAME completed upstream; truncated upstream TXT relayed with TC and retried by the client over TCP; an Alpine container using microdns as its only resolver via `--dns`; `GET /queries` and stdout `source=`; unreachable first upstream fails over after 2 s; all upstreams unreachable gives SERVFAIL. Found the binary still reported 1.0.0; project version bumped to 2.0.0.)
- [ ] Release `v2.0.0` (done by the maintainer).
