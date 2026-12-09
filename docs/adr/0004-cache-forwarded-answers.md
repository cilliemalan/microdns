# Cache forwarded answers, with a short TTL cap

v2 deliberately cached nothing, so that every forwarded query reached the upstream and upstream changes showed at once. v3 reverses this: microdns keeps **cached answers** for upstream replies, positive and negative (NXDOMAIN and NODATA, timed by the SOA minimum), keyed by name and type. It honours the upstream's TTL, capped by `MICRODNS_CACHE_MAX_TTL` (default 300 s), and holds at most `MICRODNS_CACHE_SIZE` entries (default 10000, least recently used dropped first, `0` disables). We chose this so a developer can see in the web UI which upstream names their application depends on and what they resolved to, and can pin one as a local record. The low default cap keeps most of the old "changes show quickly" property.

## Consequences

- Failures, timeouts and truncated replies are never cached.
- The cache is in memory only and lost on restart.
- Local records and zones still win. Adding a record evicts the cached answers at that name (every type, since a CNAME changes them all), and adding a zone evicts every cached answer at or below it, so the cache never holds an answer that cannot be served.
- A cached answer is no longer relayed byte for byte: it is rebuilt for each client, and its TTLs count down and never exceed what is left of its life in the cache, so clients don't keep an answer longer than microdns does.
- The query log gains a `cached` source.
