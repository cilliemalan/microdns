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
An optional label on a record naming who added it, used to list and bulk-delete one party's records. It never changes how queries are answered.
_Avoid_: Tag, session, namespace

**Wildcard record**:
A record whose name starts with `*.`, answering for any name below it that has no records of its own.
_Avoid_: Catch-all, pattern record

**Upstream**:
A real DNS resolver that microdns forwards queries to when it has no records for the name. (Planned; not in the first version.)
_Avoid_: Forwarder, parent resolver

**API key**:
The single shared secret that unlocks the HTTP API, if one is configured.
_Avoid_: Token, password
