# microdns

A small DNS server written in C++23, built as a fully static musl binary that
runs in a `FROM scratch` container image.

## Layout

| Path    | Contents                                         |
|---------|--------------------------------------------------|
| `lib/`  | `libmicrodns`, the core library (`lib/include/microdns/` for public headers) |
| `src/`  | `microdns`, the server executable                |
| `client/` | The web UI: TypeScript, Vite and ui-sdk, embedded in the executable |
| `test/` | `microdns_tests`, GoogleTest unit tests          |
| `test/integration/` | `microdns_integration_tests`, end-to-end tests against an in-process server |

All binaries are written to the root of the build directory.

## Building on the host

Requires CMake 3.30+, Ninja, a C++23 compiler (GCC 13+ or Clang 18+), Node.js
24+ and pnpm (the version is pinned in `client/package.json`; `corepack enable`
provides it). The build runs pnpm to build the web UI and embeds it in the
executable. Host builds link dynamically against your system libc.

```sh
cmake --preset debug
cmake --build --preset debug
./build/debug/microdns_tests
./build/debug/microdns_integration_tests
./build/debug/microdns
```

Use the `release` preset for an optimised build in `build/release`.

### Options

| Option            | Default | Effect                                  |
|-------------------|---------|-----------------------------------------|
| `MICRODNS_STATIC` | `OFF`   | Link executables fully statically       |
| `MICRODNS_WERROR` | `OFF`   | Treat compiler warnings as errors       |
| `MICRODNS_CLIENT_DIST` | empty | Embed this prebuilt web UI directory instead of running pnpm |

## Container image

Released images for `linux/amd64` and `linux/arm64` are published to the GitHub
Container Registry. Each release `vX.Y.Z` is tagged `X.Y.Z`, `X.Y` and `latest`:

```sh
docker pull ghcr.io/cilliemalan/microdns:latest
docker run --rm -p 53:53/udp -p 53:53/tcp -p 8080:8080 ghcr.io/cilliemalan/microdns:1.0
```

Pin `X.Y` to pick up patch releases, or `X.Y.Z` for an exact build.

### Building the image

The Dockerfile builds on Alpine (musl), links statically, runs the unit and integration
tests (a failing test fails the build) and copies the stripped binary into a
`scratch` image that runs as uid/gid 65534.

```sh
docker build -t microdns .
docker run --rm -p 53:53/udp -p 53:53/tcp -p 8080:8080 microdns
```

The process handles SIGTERM, so `docker stop` returns immediately.

## Configuration

microdns is configured only through environment variables. An invalid value
prints an error and exits with status 2.

| Variable | Default | Meaning |
|---|---|---|
| `MICRODNS_DNS_PORT` | `53` | DNS port, UDP and TCP. `0` picks an ephemeral port. |
| `MICRODNS_HTTP_PORT` | `8080` | HTTP API and web UI port. `0` picks an ephemeral port. |
| `MICRODNS_BIND` | `0.0.0.0` | Listen address for both servers. `::` listens dual-stack. |
| `MICRODNS_HTTP_BIND` | value of `MICRODNS_BIND` | Listen address for the HTTP API only, e.g. `127.0.0.1` to keep the API off the network. |
| `MICRODNS_API_KEY` | unset | Requires `Authorization: Bearer <key>` on the API (except `/healthz` and the web UI's files). Empty counts as unset. |
| `MICRODNS_DB` | unset | SQLite database path. Unset keeps records in memory only. |
| `MICRODNS_LOG_QUERIES` | `1` | `0` disables the per-query stdout log line. |
| `MICRODNS_QUERY_LOG_SIZE` | `1000` | Entries kept in memory for `GET /queries` (up to 1000000). `0` disables the query log API. |
| `MICRODNS_ZONES` | unset | Comma-separated config zones, e.g. `test,internal`. See [Zones](#zones). |
| `MICRODNS_UPSTREAM` | unset | Comma-separated upstream resolvers, e.g. `1.1.1.1,[2606:4700:4700::1111]:53`. Unset disables forwarding. See [Forwarding](#forwarding). |

The startup log lists the DNS and HTTP addresses, the zones and the upstreams.

### Persistence

The image contains an empty `/data` directory owned by 65534:65534, so a named
volume mounted there is writable:

```sh
docker run -d --name microdns \
    -p 53:53/udp -p 53:53/tcp -p 8080:8080 \
    -v microdns-data:/data -e MICRODNS_DB=/data/microdns.db \
    microdns
```

A bind mount keeps the ownership of the host directory, so it must be writable
by uid 65534 (for example `sudo chown 65534:65534 ./data`).

## Web UI

The web UI is served on the HTTP port, at `http://<host>:8080/`. When
`MICRODNS_API_KEY` is set, the page asks for the key and keeps it in the
browser tab's session storage; the page itself loads without it.

To work on it, run microdns, then start Vite's dev server, which forwards API
calls to `http://localhost:8080` (set `MICRODNS_API` to change that):

```sh
cd client
pnpm install
pnpm dev
pnpm test    # Vitest in jsdom
```

## API

Records have a `name`, a `type`, an optional `ttl` (default 0), an optional
`owner`, and the fields for their type. Names may be wildcards such as
`*.example.test`.

| Type | Fields |
|---|---|
| `A`, `AAAA` | `address` |
| `CNAME` | `target` |
| `TXT` | `text` |
| `MX` | `preference`, `exchange` |
| `SRV` | `priority`, `weight`, `port` (each 0–65535), `target` (a name, or `.` for "service not available") |
| `PTR` | `target` |

```sh
API=http://localhost:8080
AUTH="Authorization: Bearer $MICRODNS_API_KEY"   # only when a key is set

# Add one record, or an array of records (all-or-nothing). 201 when anything
# was stored; 200 when every record already existed (the stored ones are returned)
curl -s -X POST $API/records -H "$AUTH" -H 'Content-Type: application/json' \
    -d '{"name": "web.example.test", "type": "A", "address": "10.0.0.5", "ttl": 60}'
curl -s -X POST $API/records -H "$AUTH" -H 'Content-Type: application/json' \
    -d '[{"name": "www.example.test", "type": "CNAME", "target": "web.example.test"},
         {"name": "example.test", "type": "MX", "preference": 10, "exchange": "mail.example.test"},
         {"name": "example.test", "type": "TXT", "text": "v=spf1 -all", "owner": "deploy-42"},
         {"name": "_http._tcp.example.test", "type": "SRV",
          "priority": 10, "weight": 5, "port": 8080, "target": "web.example.test"},
         {"name": "5.0.0.10.in-addr.arpa", "type": "PTR", "target": "web.example.test"}]'

# Replace every record at a name and type in one step, whatever their owner.
# DNS clients see either the old set or the new one, never neither.
# Every record in the body must match the query parameters; [] deletes the set.
curl -s -X PUT "$API/records?name=web.example.test&type=A" -H "$AUTH" \
    -H 'Content-Type: application/json' \
    -d '[{"name": "web.example.test", "type": "A", "address": "10.0.0.6", "ttl": 60},
         {"name": "web.example.test", "type": "A", "address": "10.0.0.7", "ttl": 60}]'

# List (filters: name, type, owner), get and delete
curl -s "$API/records?name=example.test&type=MX" -H "$AUTH"
curl -s $API/records/1 -H "$AUTH"
curl -s -X DELETE $API/records/1 -H "$AUTH"
curl -s -X DELETE "$API/records?owner=deploy-42" -H "$AUTH"
curl -s -X DELETE "$API/records?all=true" -H "$AUTH"

# Liveness (never needs the key); 503 {"status": "dns stopped"} if the DNS thread has died
curl -s $API/healthz
```

A CNAME conflict (a CNAME next to other records at the same name) returns 409
and changes nothing, for both `POST` and `PUT`.

Then resolve with any DNS client:

```sh
dig @127.0.0.1 web.example.test A
```

### Zones

A zone marks a part of the namespace that microdns owns. Inside a zone, a name
without records gets NXDOMAIN (or NODATA) with a synthesized SOA in the
authority section, and is never forwarded. A zone's own name always exists and
answers SOA queries. Zones may nest; records can be added anywhere, inside a
zone or not, and deleting a zone keeps its records.

Zones come from `MICRODNS_ZONES` (config zones, which cannot be deleted through
the API) or from the API (API zones, stored in the database):

```sh
curl -s -X PUT $API/zones/example.test -H "$AUTH"      # 201 created, 200 if it existed
curl -s $API/zones -H "$AUTH"                          # [{"name": "example.test", "source": "api"}, ...]
curl -s -X DELETE $API/zones/example.test -H "$AUTH"   # 204; 409 for a config zone
```

The synthesized SOA has MNAME `ns.<zone>`, RNAME `hostmaster.<zone>`, serial 1
and TTL 0. There are no NS records.

### Query log

The last `MICRODNS_QUERY_LOG_SIZE` queries that got a response are kept in
memory (lost on restart). When the size is `0`, these endpoints return 404.

```sh
# Oldest first. Filters: name, type, and after=<seq> to fetch only newer entries
curl -s "$API/queries?name=web.example.test&type=A" -H "$AUTH"
curl -s "$API/queries?after=42" -H "$AUTH"
curl -s -X DELETE $API/queries -H "$AUTH"              # {"deleted": <n>}; seq keeps counting
```

An entry looks like:

```json
{"seq": 43, "time": "2026-12-08T10:15:30.123Z", "client": "172.17.0.3:41234",
 "proto": "udp", "name": "web.example.test", "type": "A", "rcode": "NOERROR",
 "answers": 2, "source": "local"}
```

`source` is `forwarded` when the answer came from an upstream, and `cached`
when it came from the answer cache, in both cases including a local CNAME chain
completed that way. The stdout log line carries the same `source=`
field. This log is independent of `MICRODNS_LOG_QUERIES`.

## Forwarding

With `MICRODNS_UPSTREAM` set, names microdns has no answer for, outside every
zone, are forwarded to the upstreams in list order. Each upstream gets 2 seconds
over UDP, plus 2 more over TCP if its reply was truncated; when all fail the
client gets SERVFAIL. Replies are relayed as received and nothing is cached.
Responses have RA=1 when an upstream is configured.

Local records always win. A local CNAME that points at a non-local name is
followed upstream, and the upstream's answer is appended to the local chain.

Upstreams must be IP literals with an optional port (`1.1.1.1`,
`1.1.1.1:5353`, `[2606:4700:4700::1111]:53`): the image has no `resolv.conf`,
so microdns does not inherit the host's resolvers.

## Using microdns as a container's resolver

Docker's `--dns` option takes an IP address, so give microdns a fixed address
on a user-defined network and point other containers at it. With an upstream
configured, microdns answers for its own records and zones and forwards
everything else, so it can be a container's only resolver:

```sh
docker network create --subnet 172.30.0.0/24 dnsnet
docker run -d --name microdns --network dnsnet --ip 172.30.0.53 \
    -e MICRODNS_ZONES=example.test -e MICRODNS_UPSTREAM=1.1.1.1,8.8.8.8 \
    -p 8080:8080 microdns
docker run --rm --network dnsnet --dns 172.30.0.53 alpine \
    sh -c 'nslookup web.example.test; nslookup example.com'
```

Without `MICRODNS_UPSTREAM`, names microdns does not know get NXDOMAIN, so
containers that also need public DNS should use it for test domains only.

## License

[MIT](LICENSE)
