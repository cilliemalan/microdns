# microdns

A DNS server in C++23. All logic lives in `libmicrodns` (`lib/`) so it is testable; `src/main.cpp` stays a thin entry point.

## Build and test

```sh
cmake --preset debug && cmake --build --preset debug
./build/debug/microdns_tests
```

- Run tests by executing `microdns_tests` directly; the project has no ctest integration. New test files go in `test/` and are added to the `microdns_tests` target.
- Binaries land in the root of the build directory (`build/<preset>/`).
- Verify the shipping build with `docker build -t microdns .`: it compiles on Alpine, links statically against musl, and runs the tests.

## Toolchain constraints

- Two compilers build this code: host GCC 13 (glibc) and Alpine's GCC (musl). Write C++23 that GCC 13 supports, e.g. `<iostream>`/`std::format` in place of `<print>`.
- Static linking (`MICRODNS_STATIC=ON`) happens only in the Docker build; host builds link dynamically.
- The runtime image is `FROM scratch`, running as uid/gid 65534: the binary gets no shell, no `/etc` files (`resolv.conf`, `passwd`, `hosts`), no CA certificates, and no shared libraries. Code that needs any of these must embed or configure it explicitly.
