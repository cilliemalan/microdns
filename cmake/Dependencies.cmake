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
