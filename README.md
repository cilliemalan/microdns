# microdns

A small DNS server written in C++23, built as a fully static musl binary that
runs in a `FROM scratch` container image.

## Layout

| Path    | Contents                                         |
|---------|--------------------------------------------------|
| `lib/`  | `libmicrodns`, the core library (`lib/include/microdns/` for public headers) |
| `src/`  | `microdns`, the server executable                |
| `test/` | `microdns_tests`, GoogleTest unit tests          |
| `test/integration/` | `microdns_integration_tests`, end-to-end tests against an in-process server |

All binaries are written to the root of the build directory.

## Building on the host

Requires CMake 3.30+, Ninja and a C++23 compiler (GCC 13+ or Clang 18+).
Host builds link dynamically against your system libc.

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
| `MICRODNS_HTTP_PORT` | `8080` | HTTP API port. `0` picks an ephemeral port. |
| `MICRODNS_BIND` | `0.0.0.0` | Listen address for both servers. `::` listens dual-stack. |
| `MICRODNS_HTTP_BIND` | value of `MICRODNS_BIND` | Listen address for the HTTP API only, e.g. `127.0.0.1` to keep the API off the network. |
| `MICRODNS_API_KEY` | unset | Requires `Authorization: Bearer <key>` on the API (except `/healthz`). Empty counts as unset. |
| `MICRODNS_DB` | unset | SQLite database path. Unset keeps records in memory only. |
| `MICRODNS_LOG_QUERIES` | `1` | `0` disables the per-query log line. |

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

## API

Records have a `name`, a `type` (`A`, `AAAA`, `CNAME`, `TXT` or `MX`), an
optional `ttl` (default 0), an optional `owner`, and the fields for their type:
`address` (A, AAAA), `target` (CNAME), `text` (TXT), or `preference` and
`exchange` (MX). Names may be wildcards such as `*.example.test`.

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
         {"name": "example.test", "type": "TXT", "text": "v=spf1 -all", "owner": "deploy-42"}]'

# List (filters: name, type, owner), get and delete
curl -s "$API/records?name=example.test&type=MX" -H "$AUTH"
curl -s $API/records/1 -H "$AUTH"
curl -s -X DELETE $API/records/1 -H "$AUTH"
curl -s -X DELETE "$API/records?owner=deploy-42" -H "$AUTH"
curl -s -X DELETE "$API/records?all=true" -H "$AUTH"

# Liveness (never needs the key); 503 {"status": "dns stopped"} if the DNS thread has died
curl -s $API/healthz
```

Then resolve with any DNS client:

```sh
dig @127.0.0.1 web.example.test A
```

## Using microdns as a container's resolver

Docker's `--dns` option takes an IP address, so give microdns a fixed address
on a user-defined network and point other containers at it:

```sh
docker network create --subnet 172.30.0.0/24 dnsnet
docker run -d --name microdns --network dnsnet --ip 172.30.0.53 microdns
docker run --rm --network dnsnet --dns 172.30.0.53 alpine nslookup web.example.test
```

microdns is authoritative only for the records it stores and does not recurse:
names it does not know get NXDOMAIN, so containers that also need public DNS
should use it for test domains only.

## License

[MIT](LICENSE)
