FROM alpine:3.24 AS build

RUN apk add --no-cache g++ cmake ninja git

WORKDIR /src
COPY . .

RUN cmake -S . -B build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DMICRODNS_STATIC=ON \
        -DCMAKE_EXE_LINKER_FLAGS=-s \
    && cmake --build build \
    && ./build/microdns_tests \
    && ./build/microdns_integration_tests \
    && mkdir /data

FROM scratch

COPY --from=build /src/build/microdns /microdns
# An empty directory owned by the runtime user, so a new named volume mounted
# at /data inherits ownership that uid 65534 can write to.
COPY --from=build --chown=65534:65534 /data /data

USER 65534:65534
ENTRYPOINT ["/microdns"]
