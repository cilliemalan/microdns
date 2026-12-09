# The client bundle does not depend on the CPU, so build and test it once on the
# build machine's own platform rather than under emulation for each target.
FROM --platform=$BUILDPLATFORM node:24-alpine AS client

# Corepack installs the pnpm version pinned in package.json's packageManager.
ENV COREPACK_ENABLE_DOWNLOAD_PROMPT=0
RUN corepack enable

WORKDIR /client
COPY client/package.json client/pnpm-lock.yaml client/pnpm-workspace.yaml ./
RUN pnpm install --frozen-lockfile
COPY client/ ./
RUN pnpm test && pnpm build

FROM alpine:3.24 AS build

RUN apk add --no-cache g++ cmake ninja git

WORKDIR /src
COPY . .
COPY --from=client /client/dist /client-dist

RUN cmake -S . -B build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DMICRODNS_STATIC=ON \
        -DMICRODNS_CLIENT_DIST=/client-dist \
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
