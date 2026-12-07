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
    && ./build/microdns_integration_tests

FROM scratch

COPY --from=build /src/build/microdns /microdns

USER 65534:65534
ENTRYPOINT ["/microdns"]
