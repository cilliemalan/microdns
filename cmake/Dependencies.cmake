# Third-party dependencies for libmicrodns, fetched at configure time.
include(FetchContent)

# nlohmann/json: header-only JSON library (release tarball with just the
# headers and CMake files, not the full repository).
FetchContent_Declare(
    nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
    URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(nlohmann_json)

# SQLite amalgamation, built as a static C library. The hash is the SHA3-256
# published on https://sqlite.org/download.html.
FetchContent_Declare(
    sqlite3
    URL https://sqlite.org/2026/sqlite-amalgamation-3550000.zip
    URL_HASH SHA3_256=d1ae05ff834bde94ce8d795034d3727ea12fae09711b96703539ba580b824214
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(sqlite3)

find_package(Threads REQUIRED)

add_library(sqlite3 STATIC ${sqlite3_SOURCE_DIR}/sqlite3.c)
target_include_directories(sqlite3 SYSTEM PUBLIC ${sqlite3_SOURCE_DIR})
target_compile_definitions(sqlite3 PRIVATE
    SQLITE_THREADSAFE=1
    SQLITE_OMIT_LOAD_EXTENSION
    SQLITE_DEFAULT_FOREIGN_KEYS=1
)
target_link_libraries(sqlite3 PUBLIC Threads::Threads)

# uWebSockets (header-only C++) and uSockets (its C networking layer). uSockets
# has no release tag matching uWebSockets v20.81.0, so it is pinned to the exact
# commit that uWebSockets v20.81.0 references as its uSockets submodule.
FetchContent_Declare(
    uwebsockets
    URL https://github.com/uNetworking/uWebSockets/archive/refs/tags/v20.81.0.tar.gz
    URL_HASH SHA256=1f33f5d633a912e8c819925ca949d78723c65c66bd82a1214a273bc721a2d7ba
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR no-cmake-build
)
FetchContent_Declare(
    usockets
    URL https://github.com/uNetworking/uSockets/archive/86097c490263ab662d62e8e7b541390bdec7d149.tar.gz
    URL_HASH SHA256=0d341b94157720d9081d47348a8cba87ae350b6607c2f7d2ccf102353cbda553
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR no-cmake-build
)
# Neither project ships a usable CMake build: SOURCE_SUBDIR points at a
# directory that does not exist, so MakeAvailable only downloads, and the
# targets are defined here.
FetchContent_MakeAvailable(uwebsockets usockets)

# uSockets as a static C library: epoll event loop, no TLS. Every backend file
# is compiled; the unused ones (libuv, GCD, io_uring, OpenSSL, QUIC) are
# guarded by their own LIBUS_USE_* macros and compile to nothing.
file(GLOB usockets_sources CONFIGURE_DEPENDS
    ${usockets_SOURCE_DIR}/src/*.c
    ${usockets_SOURCE_DIR}/src/eventing/*.c
    ${usockets_SOURCE_DIR}/src/crypto/*.c
    ${usockets_SOURCE_DIR}/src/io_uring/*.c
)
add_library(usockets STATIC ${usockets_sources})
target_include_directories(usockets SYSTEM PUBLIC ${usockets_SOURCE_DIR}/src)
# LIBUS_NO_SSL is public: uWebSockets includes libusockets.h and must see the
# same configuration.
target_compile_definitions(usockets PUBLIC LIBUS_NO_SSL)
set_target_properties(usockets PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)

add_library(uwebsockets INTERFACE)
target_include_directories(uwebsockets SYSTEM INTERFACE ${uwebsockets_SOURCE_DIR}/src)
target_compile_definitions(uwebsockets INTERFACE UWS_NO_ZLIB)
target_link_libraries(uwebsockets INTERFACE usockets)
