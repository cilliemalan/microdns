# microdns

A DNS server for development and testing. Developer applications add and remove DNS records through an HTTP API, and the server answers queries from them.

## Language

**Record**:
A single DNS answer the developer has added: a name, a type, a TTL, and the data for that type. Each record has a server-assigned id.
_Avoid_: Entry, mapping, host

**Record set**:
All records that share a name and type. A query returns the whole record set.
_Avoid_: RRset (in prose), group

**Owner**:
An optional label on a record naming who added it, used to list and bulk-delete one party's records. It never changes how queries are answered. This is not the DNS "owner name"; the name a record sits at is always called the record's name.
_Avoid_: Tag, session, namespace, owner name

**Wildcard record**:
A record whose name starts with `*.`, answering for any name below it that has no records of its own.
_Avoid_: Catch-all, pattern record

**Zone**:
A name that microdns declares as its own, together with every name below it. A zone decides only what happens to a name microdns has no records for: inside a zone the name does not exist; outside, the query can go to an upstream. Records can be added at any name, in a zone or not.
_Avoid_: Domain, local suffix, namespace

**Empty non-terminal**:
A name with no records of its own but with records below it, like `test` when only `api.test` has records. Inside a zone it exists and answers NODATA; outside every zone, with an upstream, it is forwarded like any name microdns has no records for.
_Avoid_: Parent name, intermediate name

**Upstream**:
A real DNS resolver that microdns forwards a query to when it has no records for the name and the name is outside every zone.
_Avoid_: Forwarder, parent resolver

**Cached answer**:
An answer from an upstream, positive or negative, that microdns keeps for a limited time and serves again for the same name and type without asking the upstream.
_Avoid_: Cache entry, cached record

**Local answer**:
An answer microdns builds from its own records and zones, as opposed to one relayed from an upstream.
_Avoid_: Authoritative answer (in prose), hit

**Fault**:
A rule that makes queries for one name, or one name and type, answer SERVFAIL or get no reply, checked before records, zones, the cache and upstreams. Used to test a client's handling of temporary errors. A fault is not a record.
_Avoid_: Failure record, error injection rule

**Query log**:
The record of DNS queries microdns has answered, kept so a test can check that a lookup happened.
_Avoid_: Audit log, history, trace

**API key**:
The single shared secret that unlocks the HTTP API, if one is configured.
_Avoid_: Token, password
