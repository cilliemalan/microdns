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

The Dockerfile builds on Alpine (musl), links statically, runs the unit and integration
tests (a failing test fails the build) and copies the stripped binary into a
`scratch` image that runs as an unprivileged user.

```sh
docker build -t microdns .
docker run --rm microdns
```

## License

[MIT](LICENSE)
